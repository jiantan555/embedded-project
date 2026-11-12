from __future__ import annotations

import asyncio
import hashlib
import logging
import re
import time
import uuid
from collections import deque
from datetime import datetime, timedelta
from typing import Any

from .commands import CommandManager, CommandTimeout
from .config import Settings
from .db import Database
from .evidence import EvidenceStore
from .telegram import TelegramClient
from .timeutil import display_tz, series_start, today_start, week_start
from .vision import VisionClient

log = logging.getLogger(__name__)

PIN_RE = re.compile(r"^\d{6}$")
OPEN_TYPES = {"unlock_success", "emergency_open"}


class BoxError(Exception):
    def __init__(self, reason: str, status_code: int = 200, message: str | None = None) -> None:
        super().__init__(reason)
        self.reason = reason
        self.status_code = status_code
        self.message = message or reason


class BoxService:
    def __init__(
        self,
        settings: Settings,
        db: Database,
        commands: CommandManager,
        vision: VisionClient,
        telegram: TelegramClient,
        evidence: EvidenceStore,
    ) -> None:
        self.settings = settings
        self.db = db
        self.commands = commands
        self.vision = vision
        self.telegram = telegram
        self.evidence = evidence
        self._last_status: dict[str, Any] | None = None
        self._emergency_times: deque[float] = deque()

    async def startup(self) -> None:
        token_hash = hashlib.sha256(self.settings.device_token.encode()).hexdigest()
        await self.db.upsert_device(self.settings.box_id, token_hash)

    # --- helpers ---
    async def log_event(self, event_type: str, detail: dict[str, Any] | None = None) -> int:
        return await self.db.log_event(event_type, box_id=self.settings.box_id, detail=detail)

    async def send_alert(self, text: str) -> None:
        await self.telegram.send_message(f"[{self.settings.box_id}] {text}")

    async def send_alert_photo(self, image: bytes, caption: str) -> None:
        await self.telegram.send_photo(image, f"[{self.settings.box_id}] {caption}")

    async def box_online(self) -> bool:
        last_seen = await self.db.last_seen(self.settings.box_id)
        return (
            last_seen is not None and int(time.time()) - last_seen <= self.settings.online_window_s
        )

    @property
    def last_status(self) -> dict[str, Any] | None:
        return self._last_status

    async def _enqueue(
        self, command_type: str, payload: dict[str, Any], timeout_s: float
    ) -> dict[str, Any]:
        try:
            return await self.commands.enqueue(
                self.settings.box_id, command_type, payload, timeout_s=timeout_s
            )
        except CommandTimeout as exc:
            raise BoxError("BOX_OFFLINE", message="board did not respond") from exc

    @staticmethod
    def _require_ok(ack: dict[str, Any]) -> dict[str, Any]:
        if ack.get("status") != "ok":
            raise BoxError("BOARD_ERROR", message=str(ack.get("result") or "board error"))
        result = ack.get("result")
        return result if isinstance(result, dict) else {}

    # --- admin / board commands ---
    async def issue_pin(
        self, ttl_min: int | None = None, *, actor: str = "admin"
    ) -> dict[str, Any]:
        ttl = self.settings.pin_ttl_min if ttl_min is None else int(ttl_min)
        ttl = max(1, min(1440, ttl))
        ack = await self._enqueue("issue_pin", {"ttl_min": ttl}, self.settings.issue_timeout_s)
        result = self._require_ok(ack)
        await self.log_event(
            "pin_issued",
            {"actor": actor, "ttl_min": ttl, "expires_at": result.get("expires_at", 0)},
        )
        if result.get("telegram_ok") is False:
            await self.log_event("pin_delivery_failed", {"actor": actor})
        return {**result, "command_id": ack["command_id"]}

    async def revoke_pin(self, *, actor: str = "admin") -> dict[str, Any]:
        ack = await self._enqueue("revoke_pin", {}, self.settings.issue_timeout_s)
        result = self._require_ok(ack)
        await self.log_event("pin_revoked", {"actor": actor})
        return {**result, "command_id": ack["command_id"]}

    async def clear_lockout(self, *, actor: str = "admin") -> dict[str, Any]:
        ack = await self._enqueue("clear_lockout", {}, self.settings.issue_timeout_s)
        result = self._require_ok(ack)
        await self.log_event("lockout_cleared", {"actor": actor})
        return {**result, "command_id": ack["command_id"]}

    async def status(self, *, timeout_s: float = 5.0) -> dict[str, Any]:
        ack = await self._enqueue("status", {}, timeout_s)
        result = self._require_ok(ack)
        self._last_status = result
        return {**result, "command_id": ack["command_id"]}

    async def verify(self, pin: str, request_id: str) -> dict[str, Any]:
        # The PIN is forwarded once and never logged or persisted.
        ack = await self._enqueue(
            "verify_pin",
            {"pin": pin, "request_id": request_id},
            self.settings.verify_timeout_s,
        )
        result = self._require_ok(ack)
        return {**result, "command_id": ack["command_id"]}

    async def unlock(
        self, duration_ms: int | None = None, *, emergency: bool = False
    ) -> dict[str, Any]:
        duration = self.settings.clamp_duration(duration_ms)
        command = "emergency_unlock" if emergency else "unlock"
        ack = await self._enqueue(
            command, {"duration_ms": duration}, self.settings.unlock_timeout_s
        )
        result = self._require_ok(ack)
        return {
            **result,
            "command_id": ack["command_id"],
            "duration_ms": self.settings.clamp_duration(result.get("duration_ms", duration)),
        }

    # --- courier flow ---
    async def unlock_request(
        self, pin: str, image: bytes, mime: str, *, ip: str = "unknown"
    ) -> dict[str, Any]:
        if not PIN_RE.match(pin):
            raise BoxError("BAD_REQUEST", status_code=400, message="PIN must be 6 digits")

        if not await self.box_online():
            event_id = await self.log_event("box_offline", {"ip": ip, "stage": "precheck"})
            await self.evidence.save(image, mime, "box_offline", event_id)
            await self.send_alert("Unlock attempt rejected: the box is offline.")
            raise BoxError("BOX_OFFLINE")

        request_id = f"r_{uuid.uuid4().hex}"
        try:
            verdict = await self.verify(pin, request_id)
        except BoxError:
            event_id = await self.log_event("box_offline", {"ip": ip, "stage": "verify"})
            await self.evidence.save(image, mime, "box_offline", event_id)
            await self.send_alert("Unlock attempt failed: the box did not answer the PIN check.")
            raise

        if not verdict.get("pin_ok"):
            attempts_left = verdict.get("attempts_left")
            if verdict.get("locked_out"):
                already_alerted = await self.db.event_exists_since(
                    "pin_locked_out", int(time.time()) - 600, self.settings.box_id
                )
                event_id = await self.log_event(
                    "pin_locked_out", {"ip": ip, "attempts_left": attempts_left}
                )
                if not already_alerted:
                    await self.evidence.save(image, mime, "locked_out", event_id)
                    await self.send_alert_photo(
                        image, "Lockout triggered after repeated wrong PINs. Box is locked."
                    )
                raise BoxError("LOCKED_OUT", status_code=429)
            event_id = await self.log_event(
                "pin_invalid", {"ip": ip, "attempts_left": attempts_left}
            )
            await self.evidence.save(image, mime, "invalid_pin", event_id)
            raise BoxError("INVALID_PIN")

        # PIN accepted. Check presence unless an admin has opened a short window.
        override_used = await self.face_override_active()
        if override_used:
            pass
        else:
            vision = await self.vision.check(image, mime)
            if vision.error is not None:
                event_id = await self.log_event("vision_error", {"ip": ip, "error": vision.error})
                await self.evidence.save(image, mime, "vision_error", event_id)
                await self.send_alert(
                    f"Vision unavailable ({vision.error}); the box stayed locked."
                )
                raise BoxError("VISION_UNAVAILABLE")
            if vision.faces == 0:
                event_id = await self.log_event("no_face", {"ip": ip})
                await self.evidence.save(image, mime, "no_face", event_id)
                await self.send_alert_photo(image, "No face detected; the box stayed locked.")
                raise BoxError("NO_FACE")

        try:
            ack = await self.unlock(self.settings.unlock_default_ms)
        except BoxError:
            event_id = await self.log_event("unlock_ack_failed", {"ip": ip})
            await self.evidence.save(image, mime, "ack_failed", event_id)
            await self.send_alert("Unlock was not acknowledged; the box stayed locked.")
            raise

        if ack.get("status") is not None and ack.get("status") != "ok":
            event_id = await self.log_event("unlock_ack_failed", {"ip": ip})
            await self.evidence.save(image, mime, "ack_failed", event_id)
            await self.send_alert("Unlock was not confirmed by the board; the box stayed locked.")
            raise BoxError("BOX_OFFLINE")
        if not ack.get("actuated"):
            event_id = await self.log_event("unlock_ack_failed", {"ip": ip})
            await self.evidence.save(image, mime, "ack_failed", event_id)
            await self.send_alert("Unlock was not confirmed by the board; the box stayed locked.")
            raise BoxError("BOX_OFFLINE")

        event_id = await self.log_event(
            "unlock_success",
            {
                "ip": ip,
                "duration_ms": ack.get("duration_ms"),
                "command_id": ack.get("command_id"),
                "face_override": override_used,
            },
        )
        await self.evidence.save(image, mime, "success", event_id)
        await self.send_alert_photo(image, "Parcel box unlocked (PIN + face check).")
        return {
            "command_id": ack["command_id"],
            "box_acked": True,
            "duration_ms": ack.get("duration_ms"),
        }

    # --- break-glass ---
    async def emergency_unlock(
        self, *, reason: str, actor: str, ip: str = "unknown"
    ) -> dict[str, Any]:
        if not self.settings.allow_emergency_open:
            raise BoxError("EMERGENCY_DISABLED", status_code=403)
        reason = reason.strip()[:200]
        if not reason:
            raise BoxError("BAD_REQUEST", status_code=400, message="reason is required")

        now = time.time()
        while self._emergency_times and now - self._emergency_times[0] > 3600:
            self._emergency_times.popleft()
        last_5min = sum(1 for ts in self._emergency_times if now - ts <= 300)
        if (
            last_5min >= self.settings.emergency_per_5min
            or len(self._emergency_times) >= self.settings.emergency_per_hour
        ):
            raise BoxError("RATE_LIMITED", status_code=429)

        if not await self.box_online():
            await self.log_event(
                "emergency_failed", {"reason": reason, "actor": actor, "ip": ip, "error": "offline"}
            )
            raise BoxError("BOX_OFFLINE")

        self._emergency_times.append(now)
        try:
            ack = await self.unlock(emergency=True)
        except BoxError:
            await self.log_event(
                "emergency_failed", {"reason": reason, "actor": actor, "ip": ip, "error": "no_ack"}
            )
            await self.send_alert(f"EMERGENCY OPEN failed (no board ack). Reason: {reason}")
            raise

        await self.log_event(
            "emergency_open",
            {"reason": reason, "actor": actor, "ip": ip, "command_id": ack.get("command_id")},
        )
        await self.send_alert(
            f"EMERGENCY OPEN: PIN and camera bypassed by {actor}. Reason: {reason}"
        )
        return {
            "command_id": ack["command_id"],
            "box_acked": True,
            "duration_ms": ack.get("duration_ms"),
        }

    # --- face override ---
    async def face_override_until(self) -> int | None:
        raw = await self.db.get_setting("face_override_until")
        if raw is None:
            return None
        try:
            until = int(raw)
        except ValueError:
            await self.db.delete_setting("face_override_until")
            return None
        if until <= int(time.time()):
            await self.db.delete_setting("face_override_until")
            return None
        return until

    async def face_override_active(self) -> bool:
        return await self.face_override_until() is not None

    async def set_face_override(
        self,
        *,
        enabled: bool,
        minutes: int | None = None,
        actor: str = "admin",
        ip: str = "unknown",
    ) -> dict[str, Any]:
        if not enabled:
            await self.db.delete_setting("face_override_until")
            await self.log_event("face_override_off", {"actor": actor, "ip": ip})
            await self.send_alert(f"Face check re-enabled by {actor}.")
            return {"enabled": False, "until": None}

        minutes = self.settings.face_override_minutes if minutes is None else int(minutes)
        minutes = max(1, min(60, minutes))
        until = int(time.time()) + minutes * 60
        await self.db.set_setting("face_override_until", str(until))
        await self.log_event(
            "face_override_on", {"actor": actor, "ip": ip, "minutes": minutes, "until": until}
        )
        await self.send_alert(
            f"Face check skipped for {minutes} min by {actor}. PIN is still required."
        )
        return {"enabled": True, "until": until, "minutes": minutes}

    # --- Telegram admin commands ---
    async def handle_telegram_command(self, command: str, args: list[str], chat_id: str) -> str:
        try:
            if command == "newpin":
                ttl = None
                if args:
                    try:
                        ttl = int(args[0])
                    except ValueError:
                        return "Usage: /newpin [ttl_min]"
                await self.issue_pin(ttl, actor=f"telegram:{chat_id}")
                return "New PIN issued. The board sent it to this chat."
            if command == "revoke":
                await self.revoke_pin(actor=f"telegram:{chat_id}")
                return "PIN revoked."
            if command == "clear_lockout":
                await self.clear_lockout(actor=f"telegram:{chat_id}")
                return "Lockout cleared."
            if command == "status":
                try:
                    status = await asyncio.wait_for(self.status(timeout_s=5.0), timeout=6.0)
                except (TimeoutError, BoxError):
                    online = await self.box_online()
                    return f"Box {'online' if online else 'offline'}; no live status."
                return (
                    f"Box online. PIN active={status.get('pin_active')} used={status.get('used')} "
                    f"expired={status.get('expired')} locked_out={status.get('locked_out')} "
                    f"uptime={status.get('uptime_s')}s rssi={status.get('rssi')}"
                )
            if command == "help":
                return (
                    "Commands: /newpin [ttl_min], /revoke, /clear_lockout, /status, /help\n"
                    "Emergency open is dashboard-only (audited)."
                )
            return "Unknown command. Try /help."
        except BoxError as exc:
            return f"{exc.reason}: {exc.message}"


async def compute_stats(db: Database, settings: Settings) -> dict[str, Any]:
    tz = display_tz(settings)
    now = datetime.now(tz)
    today_ts = today_start(settings, now)
    week_ts = week_start(settings, now)
    start_ts = series_start(settings, 14, now)

    rows = await db.fetchall(
        "SELECT ts, type FROM events WHERE ts >= ? ORDER BY ts ASC", (start_ts,)
    )
    week_ago = int((now - timedelta(days=7)).timestamp())
    opens_today = opens_week = failed_7d = no_face_7d = vision_error_7d = 0
    buckets: dict[str, int] = {}
    for i in range(14):
        day = (now.date() - timedelta(days=13 - i)).isoformat()
        buckets[day] = 0

    for row in rows:
        ts = int(row["ts"])
        event_type = str(row["type"])
        is_open = event_type in OPEN_TYPES
        if is_open and ts >= today_ts:
            opens_today += 1
        if is_open and ts >= week_ts:
            opens_week += 1
        if ts >= week_ago:
            if event_type in {"pin_invalid", "pin_locked_out"}:
                failed_7d += 1
            elif event_type == "no_face":
                no_face_7d += 1
            elif event_type == "vision_error":
                vision_error_7d += 1
        if is_open:
            day = datetime.fromtimestamp(ts, tz).date().isoformat()
            if day in buckets:
                buckets[day] += 1

    total_row = await db.fetchone("SELECT COUNT(*) AS n FROM events WHERE type = 'emergency_open'")
    emergency_total = int(total_row["n"]) if total_row is not None else 0
    last_row = await db.fetchone(
        "SELECT MAX(ts) AS ts FROM events WHERE type IN ('unlock_success', 'emergency_open')"
    )
    last_unlock_ts = (
        int(last_row["ts"]) if last_row is not None and last_row["ts"] is not None else None
    )

    counts_rows = await db.fetchall(
        "SELECT type, COUNT(*) AS n FROM events WHERE ts >= ? GROUP BY type", (week_ago,)
    )
    counts_by_type = {str(row["type"]): int(row["n"]) for row in counts_rows}

    return {
        "box_id": settings.box_id,
        "timezone": str(tz),
        "generated_at": int(time.time()),
        "today_start": today_ts,
        "week_start": week_ts,
        "opens_today": opens_today,
        "opens_week": opens_week,
        "failed_7d": failed_7d,
        "no_face_7d": no_face_7d,
        "vision_error_7d": vision_error_7d,
        "emergency_total": emergency_total,
        "last_unlock_ts": last_unlock_ts,
        "series": [{"date": day, "opens": count} for day, count in buckets.items()],
        "counts_by_type_7d": counts_by_type,
    }
