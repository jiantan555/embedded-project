from __future__ import annotations

import asyncio
import logging
import time
import uuid
from datetime import datetime
from pathlib import Path
from typing import Any

from .config import Settings
from .db import Database

log = logging.getLogger(__name__)

SAVE_OUTCOMES = {
    "success",
    "no_face",
    "vision_error",
    "locked_out",
    "box_offline",
    "ack_failed",
    "emergency",
}

MIME_EXT = {
    "image/jpeg": "jpg",
    "image/jpg": "jpg",
    "image/png": "png",
    "image/webp": "webp",
}


def _tz(settings: Settings):
    if settings.display_tz:
        from zoneinfo import ZoneInfo

        return ZoneInfo(settings.display_tz)
    return datetime.now().astimezone().tzinfo


class EvidenceStore:
    def __init__(self, settings: Settings, db: Database) -> None:
        self.settings = settings
        self.db = db
        self.root = Path(settings.evidence_dir)

    def enabled(self) -> bool:
        return self.settings.evidence_mode != "off"

    def should_save(self, outcome: str) -> bool:
        if self.settings.evidence_mode == "off":
            return False
        if self.settings.evidence_mode == "all":
            return True
        return outcome in SAVE_OUTCOMES

    async def save(
        self, image: bytes, mime: str, outcome: str, event_id: int | None
    ) -> dict[str, Any] | None:
        if not self.should_save(outcome) or not image:
            return None
        ext = MIME_EXT.get(mime.lower(), "jpg")
        evidence_id = f"e_{uuid.uuid4().hex}"
        day = datetime.now(_tz(self.settings)).strftime("%Y%m%d")
        relative = Path(day) / f"{evidence_id}.{ext}"
        absolute = self.root / relative

        def _write() -> None:
            absolute.parent.mkdir(parents=True, exist_ok=True)
            absolute.write_bytes(image)

        await asyncio.to_thread(_write)
        ts = int(time.time())
        await self.db.add_evidence(
            evidence_id,
            event_id=event_id,
            ts=ts,
            outcome=outcome,
            path=str(relative),
            size=len(image),
            mime=mime,
        )
        return {
            "id": evidence_id,
            "ts": ts,
            "outcome": outcome,
            "bytes": len(image),
            "mime": mime,
        }

    def absolute_path(self, relative: str) -> Path | None:
        root = self.root.resolve()
        candidate = (self.root / relative).resolve()
        if not candidate.is_relative_to(root):
            return None
        return candidate

    async def prune(self) -> int:
        """Delete expired evidence, then oldest rows until under the size cap."""
        deleted = 0
        cutoff = int(time.time()) - self.settings.evidence_retention_days * 86400
        rows = await self.db.fetchall(
            "SELECT id, path FROM evidence WHERE ts < ? ORDER BY ts ASC", (cutoff,)
        )
        for row in rows:
            await self._delete_file(row["path"])
            await self.db.delete_evidence([row["id"]])
            deleted += 1

        row = await self.db.fetchone("SELECT COALESCE(SUM(bytes), 0) AS total FROM evidence")
        total = int(row["total"]) if row is not None else 0
        cap = self.settings.evidence_max_mb * 1024 * 1024
        if total > cap:
            rows = await self.db.fetchall("SELECT id, path, bytes FROM evidence ORDER BY ts ASC")
            for row in rows:
                if total <= cap:
                    break
                await self._delete_file(row["path"])
                await self.db.delete_evidence([row["id"]])
                total -= int(row["bytes"])
                deleted += 1
        if deleted:
            log.info("pruned %d evidence file(s)", deleted)
        return deleted

    async def _delete_file(self, relative: str) -> None:
        path = self.absolute_path(relative)
        if path is None:
            return
        try:
            await asyncio.to_thread(path.unlink, True)
        except OSError:
            log.warning("could not delete evidence file")

    async def prune_loop(self, interval_s: int = 3600) -> None:
        while True:
            try:
                await self.prune()
            except asyncio.CancelledError:
                raise
            except Exception:
                log.exception("evidence prune failed")
            await asyncio.sleep(interval_s)
