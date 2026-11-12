from __future__ import annotations

import time

import pytest
from app.db import Database


@pytest.fixture
async def db(tmp_path):
    database = Database(tmp_path / "test.db")
    await database.connect()
    try:
        yield database
    finally:
        await database.close()


async def test_ack_is_idempotent(db: Database) -> None:
    first = await db.record_ack("c_1", "box01", "ok", {"actuated": True})
    second = await db.record_ack("c_1", "box01", "error", {"actuated": False})
    assert first is True
    assert second is False
    stored = await db.get_ack("c_1")
    assert stored is not None
    assert stored["status"] == "ok"
    assert stored["result"] == {"actuated": True}


async def test_events_are_ordered_and_filterable(db: Database) -> None:
    await db.log_event("pin_issued", box_id="box01", detail={"ttl_min": 60})
    await db.log_event("unlock_success", box_id="box01", detail={"duration_ms": 5000})
    rows = await db.list_events(limit=10, box_id="box01")
    assert [row["type"] for row in rows] == ["unlock_success", "pin_issued"]
    filtered = await db.list_events(limit=10, event_type="pin_issued", box_id="box01")
    assert len(filtered) == 1
    assert filtered[0]["detail"] == {"ttl_min": 60}


async def test_event_exists_since(db: Database) -> None:
    now = int(time.time())
    await db.log_event("pin_locked_out", box_id="box01")
    assert await db.event_exists_since("pin_locked_out", now - 5, "box01") is True
    assert await db.event_exists_since("pin_locked_out", now + 5, "box01") is False


async def test_device_last_seen(db: Database) -> None:
    await db.upsert_device("box01", "hash")
    assert await db.last_seen("box01") is None
    await db.touch_device("box01")
    seen = await db.last_seen("box01")
    assert seen is not None and abs(seen - int(time.time())) < 3


async def test_settings_round_trip(db: Database) -> None:
    await db.set_setting("face_override_until", "123")
    assert await db.get_setting("face_override_until") == "123"
    await db.delete_setting("face_override_until")
    assert await db.get_setting("face_override_until") is None


async def test_evidence_rows(db: Database, tmp_path) -> None:
    await db.add_evidence(
        "e_1",
        event_id=1,
        ts=int(time.time()),
        outcome="success",
        path="x.jpg",
        size=3,
        mime="image/jpeg",
    )
    rows = await db.list_evidence(limit=10, outcome="success")
    assert len(rows) == 1
    assert await db.get_evidence("e_1") is not None
    await db.delete_evidence(["e_1"])
    assert await db.get_evidence("e_1") is None
