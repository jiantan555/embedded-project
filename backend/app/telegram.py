from __future__ import annotations

import asyncio
import logging
from collections.abc import Awaitable, Callable
from pathlib import Path

import httpx

log = logging.getLogger(__name__)

CommandHandler = Callable[[str, list[str], str], Awaitable[str]]


class TelegramClient:
    """Minimal Bot API client. Never logs the request URL (it contains the token)."""

    def __init__(self, token: str, admin_chat_id: str, timeout_s: float = 10.0) -> None:
        self.token = token
        self.admin_chat_id = admin_chat_id
        self.timeout_s = timeout_s

    @property
    def enabled(self) -> bool:
        return bool(self.token and self.admin_chat_id)

    def _url(self, method: str) -> str:
        return f"https://api.telegram.org/bot{self.token}/{method}"

    async def send_message(self, text: str, chat_id: str | None = None) -> bool:
        if not self.enabled:
            log.debug("telegram disabled; message dropped")
            return False
        try:
            async with httpx.AsyncClient(timeout=self.timeout_s) as client:
                response = await client.post(
                    self._url("sendMessage"),
                    json={"chat_id": chat_id or self.admin_chat_id, "text": text},
                )
            if response.status_code >= 400:
                log.warning("telegram sendMessage failed: HTTP %s", response.status_code)
                return False
            return True
        except httpx.HTTPError as exc:
            log.warning("telegram sendMessage failed: %s", type(exc).__name__)
            return False

    async def send_photo(self, image: bytes, caption: str, chat_id: str | None = None) -> bool:
        if not self.enabled:
            log.debug("telegram disabled; photo dropped")
            return False
        try:
            async with httpx.AsyncClient(timeout=self.timeout_s) as client:
                response = await client.post(
                    self._url("sendPhoto"),
                    data={"chat_id": chat_id or self.admin_chat_id, "caption": caption},
                    files={"photo": ("frame.jpg", image, "image/jpeg")},
                )
            if response.status_code >= 400:
                log.warning("telegram sendPhoto failed: HTTP %s", response.status_code)
                return False
            return True
        except httpx.HTTPError as exc:
            log.warning("telegram sendPhoto failed: %s", type(exc).__name__)
            return False

    async def get_updates(self, offset: int) -> list[dict]:
        async with httpx.AsyncClient(timeout=max(35.0, self.timeout_s)) as client:
            response = await client.get(
                self._url("getUpdates"),
                params={"offset": offset, "timeout": 25, "allowed_updates": '["message"]'},
            )
        response.raise_for_status()
        payload = response.json()
        if not payload.get("ok"):
            return []
        updates = payload.get("result", [])
        return updates if isinstance(updates, list) else []


class TelegramPoller:
    """Only the relay polls getUpdates. The board only sends messages."""

    def __init__(
        self,
        client: TelegramClient,
        handler: CommandHandler,
        offset_path: Path,
    ) -> None:
        self.client = client
        self.handler = handler
        self.offset_path = Path(offset_path)
        self._task: asyncio.Task[None] | None = None
        self._stop = asyncio.Event()

    def start(self) -> asyncio.Task[None] | None:
        if not self.client.enabled:
            log.info("telegram poller disabled (no token/chat id)")
            return None
        self._task = asyncio.create_task(self.run(), name="telegram-poller")
        return self._task

    async def stop(self) -> None:
        self._stop.set()
        if self._task is not None:
            self._task.cancel()
            try:
                await self._task
            except asyncio.CancelledError:
                pass
            except Exception as exc:  # noqa: BLE001 - shutdown best effort
                log.debug("telegram poller shutdown: %s", type(exc).__name__)
            self._task = None

    def _read_offset(self) -> int:
        try:
            return int(self.offset_path.read_text(encoding="utf-8").strip())
        except (FileNotFoundError, ValueError, OSError):
            return 0

    def _write_offset(self, offset: int) -> None:
        try:
            self.offset_path.parent.mkdir(parents=True, exist_ok=True)
            self.offset_path.write_text(str(offset), encoding="utf-8")
        except OSError:
            log.warning("could not persist telegram offset")

    async def run(self) -> None:
        offset = self._read_offset()
        log.info("telegram poller started")
        while not self._stop.is_set():
            try:
                updates = await self.client.get_updates(offset)
            except asyncio.CancelledError:
                raise
            except Exception as exc:  # noqa: BLE001 - network loop
                log.warning("telegram getUpdates failed: %s", type(exc).__name__)
                await asyncio.sleep(2)
                continue

            for update in updates:
                update_id = int(update.get("update_id", 0))
                if update_id:
                    offset = update_id + 1
                    self._write_offset(offset)
                message = update.get("message") or {}
                chat = message.get("chat") or {}
                chat_id = str(chat.get("id", ""))
                text = (message.get("text") or "").strip()
                if chat_id != str(self.client.admin_chat_id):
                    continue
                if not text.startswith("/"):
                    continue
                parts = text.split()
                command = parts[0].split("@", 1)[0].lstrip("/").lower()
                args = parts[1:]
                try:
                    reply = await self.handler(command, args, chat_id)
                except Exception:
                    log.exception("telegram command failed")
                    reply = "Command failed. Check the relay logs."
                if reply:
                    await self.client.send_message(reply)
            await asyncio.sleep(1)
