from __future__ import annotations

import json
import time
from collections.abc import Iterable, Sequence
from pathlib import Path
from typing import Any

import aiosqlite

SCHEMA = """
CREATE TABLE IF NOT EXISTS events (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    ts INTEGER NOT NULL,
    type TEXT NOT NULL,
    box_id TEXT,
    detail TEXT
);
CREATE INDEX IF NOT EXISTS idx_events_ts ON events(ts);
CREATE INDEX IF NOT EXISTS idx_events_type_ts ON events(type, ts);

CREATE TABLE IF NOT EXISTS acks (
    command_id TEXT PRIMARY KEY,
    box_id TEXT NOT NULL,
    status TEXT NOT NULL,
    result TEXT,
    acked_at INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS devices (
    box_id TEXT PRIMARY KEY,
    token_hash TEXT NOT NULL,
    last_seen INTEGER
);

CREATE TABLE IF NOT EXISTS evidence (
    id TEXT PRIMARY KEY,
    event_id INTEGER,
    ts INTEGER NOT NULL,
    outcome TEXT NOT NULL,
    path TEXT NOT NULL,
    bytes INTEGER NOT NULL,
    mime TEXT NOT NULL
);
CREATE INDEX IF NOT EXISTS idx_evidence_ts ON evidence(ts);
CREATE INDEX IF NOT EXISTS idx_evidence_outcome_ts ON evidence(outcome, ts);

CREATE TABLE IF NOT EXISTS settings (
    key TEXT PRIMARY KEY,
    value TEXT NOT NULL
);
"""


def _json(detail: dict[str, Any] | None) -> str | None:
    if detail is None:
        return None
    return json.dumps(detail, separators=(",", ":"), default=str)


class Database:
    """Thin async wrapper around a single aiosqlite connection.

    The relay is intentionally single-process/single-worker; one connection
    keeps SQLite simple and serializable.
    """

    def __init__(self, path: str | Path) -> None:
        self.path = Path(path)
        self._conn: aiosqlite.Connection | None = None

    async def connect(self) -> None:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self._conn = await aiosqlite.connect(self.path)
        self._conn.row_factory = aiosqlite.Row
        await self._conn.execute("PRAGMA journal_mode=WAL")
        await self._conn.execute("PRAGMA foreign_keys=ON")
        await self._conn.executescript(SCHEMA)
        await self._conn.commit()

    async def close(self) -> None:
        if self._conn is not None:
            await self._conn.close()
            self._conn = None

    @property
    def conn(self) -> aiosqlite.Connection:
        if self._conn is None:
            raise RuntimeError("database not connected")
        return self._conn

    async def execute(self, sql: str, params: Sequence[Any] = ()) -> aiosqlite.Cursor:
        cursor = await self.conn.execute(sql, params)
        await self.conn.commit()
        return cursor

    async def fetchall(self, sql: str, params: Sequence[Any] = ()) -> list[aiosqlite.Row]:
        cursor = await self.conn.execute(sql, params)
        return list(await cursor.fetchall())

    async def fetchone(self, sql: str, params: Sequence[Any] = ()) -> aiosqlite.Row | None:
        cursor = await self.conn.execute(sql, params)
        return await cursor.fetchone()

    # --- events ---
    async def log_event(
        self, event_type: str, *, box_id: str | None = None, detail: dict[str, Any] | None = None
    ) -> int:
        cursor = await self.execute(
            "INSERT INTO events (ts, type, box_id, detail) VALUES (?, ?, ?, ?)",
            (int(time.time()), event_type, box_id, _json(detail)),
        )
        return int(cursor.lastrowid or 0)

    async def event_exists_since(
        self, event_type: str, since_ts: int, box_id: str | None = None
    ) -> bool:
        if box_id is None:
            row = await self.fetchone(
                "SELECT 1 AS hit FROM events WHERE type = ? AND ts >= ? LIMIT 1",
                (event_type, since_ts),
            )
        else:
            row = await self.fetchone(
                "SELECT 1 AS hit FROM events WHERE type = ? AND box_id = ? AND ts >= ? LIMIT 1",
                (event_type, box_id, since_ts),
            )
        return row is not None

    async def list_events(
        self,
        *,
        limit: int = 50,
        before_ts: int | None = None,
        event_type: str | None = None,
        box_id: str | None = None,
    ) -> list[dict[str, Any]]:
        clauses: list[str] = []
        params: list[Any] = []
        if before_ts is not None:
            clauses.append("ts < ?")
            params.append(before_ts)
        if event_type:
            clauses.append("type = ?")
            params.append(event_type)
        if box_id:
            clauses.append("box_id = ?")
            params.append(box_id)
        where = f"WHERE {' AND '.join(clauses)}" if clauses else ""
        params.append(limit)
        rows = await self.fetchall(
            f"SELECT id, ts, type, box_id, detail FROM events {where} ORDER BY ts DESC, id DESC LIMIT ?",
            params,
        )
        return [
            {
                "id": row["id"],
                "ts": row["ts"],
                "type": row["type"],
                "box_id": row["box_id"],
                "detail": json.loads(row["detail"]) if row["detail"] else None,
            }
            for row in rows
        ]

    # --- acks ---
    async def record_ack(
        self, command_id: str, box_id: str, status: str, result: dict[str, Any] | None
    ) -> bool:
        cursor = await self.execute(
            "INSERT OR IGNORE INTO acks (command_id, box_id, status, result, acked_at) "
            "VALUES (?, ?, ?, ?, ?)",
            (command_id, box_id, status, _json(result), int(time.time())),
        )
        return (cursor.rowcount or 0) > 0

    async def get_ack(self, command_id: str) -> dict[str, Any] | None:
        row = await self.fetchone("SELECT * FROM acks WHERE command_id = ?", (command_id,))
        if row is None:
            return None
        return {
            "command_id": row["command_id"],
            "box_id": row["box_id"],
            "status": row["status"],
            "result": json.loads(row["result"]) if row["result"] else None,
            "acked_at": row["acked_at"],
        }

    # --- devices ---
    async def upsert_device(self, box_id: str, token_hash: str) -> None:
        await self.execute(
            "INSERT INTO devices (box_id, token_hash, last_seen) VALUES (?, ?, NULL) "
            "ON CONFLICT(box_id) DO UPDATE SET token_hash = excluded.token_hash",
            (box_id, token_hash),
        )

    async def touch_device(self, box_id: str) -> None:
        await self.execute(
            "UPDATE devices SET last_seen = ? WHERE box_id = ?", (int(time.time()), box_id)
        )

    async def get_device(self, box_id: str) -> dict[str, Any] | None:
        row = await self.fetchone("SELECT * FROM devices WHERE box_id = ?", (box_id,))
        return dict(row) if row is not None else None

    async def last_seen(self, box_id: str) -> int | None:
        row = await self.fetchone("SELECT last_seen FROM devices WHERE box_id = ?", (box_id,))
        return int(row["last_seen"]) if row is not None and row["last_seen"] is not None else None

    # --- settings (runtime state; no secrets) ---
    async def set_setting(self, key: str, value: str) -> None:
        await self.execute(
            "INSERT INTO settings (key, value) VALUES (?, ?) "
            "ON CONFLICT(key) DO UPDATE SET value = excluded.value",
            (key, value),
        )

    async def get_setting(self, key: str) -> str | None:
        row = await self.fetchone("SELECT value FROM settings WHERE key = ?", (key,))
        return str(row["value"]) if row is not None else None

    async def delete_setting(self, key: str) -> None:
        await self.execute("DELETE FROM settings WHERE key = ?", (key,))

    # --- evidence ---
    async def add_evidence(
        self,
        evidence_id: str,
        *,
        event_id: int | None,
        ts: int,
        outcome: str,
        path: str,
        size: int,
        mime: str,
    ) -> None:
        await self.execute(
            "INSERT INTO evidence (id, event_id, ts, outcome, path, bytes, mime) VALUES (?, ?, ?, ?, ?, ?, ?)",
            (evidence_id, event_id, ts, outcome, path, size, mime),
        )

    async def list_evidence(
        self, *, limit: int = 24, before_ts: int | None = None, outcome: str | None = None
    ) -> list[dict[str, Any]]:
        clauses: list[str] = []
        params: list[Any] = []
        if before_ts is not None:
            clauses.append("ts < ?")
            params.append(before_ts)
        if outcome:
            clauses.append("outcome = ?")
            params.append(outcome)
        where = f"WHERE {' AND '.join(clauses)}" if clauses else ""
        params.append(limit)
        rows = await self.fetchall(
            f"SELECT id, event_id, ts, outcome, path, bytes, mime FROM evidence {where} "
            "ORDER BY ts DESC LIMIT ?",
            params,
        )
        return [dict(row) for row in rows]

    async def get_evidence(self, evidence_id: str) -> dict[str, Any] | None:
        row = await self.fetchone("SELECT * FROM evidence WHERE id = ?", (evidence_id,))
        return dict(row) if row is not None else None

    async def delete_evidence(self, evidence_ids: Iterable[str]) -> None:
        ids = list(evidence_ids)
        if not ids:
            return
        placeholders = ",".join("?" for _ in ids)
        await self.execute(f"DELETE FROM evidence WHERE id IN ({placeholders})", ids)
