from __future__ import annotations

import asyncio
import time

import pytest
from app.commands import CommandManager, CommandTimeout


async def test_enqueue_waits_for_ack() -> None:
    manager = CommandManager(ttl_s=30)
    seen: list[dict] = []

    async def board() -> None:
        command = await manager.next_command("box01", 1.0)
        assert command is not None
        seen.append(command)
        manager.resolve_ack(command["id"], "ok", {"actuated": True})

    task = asyncio.create_task(board())
    ack = await manager.enqueue("box01", "unlock", {"duration_ms": 1000}, timeout_s=1.0)
    await task
    assert ack["status"] == "ok"
    assert ack["result"] == {"actuated": True}
    assert ack["type"] == "unlock"
    assert seen[0]["id"] == ack["command_id"]
    assert seen[0]["payload"] == {"duration_ms": 1000}


async def test_enqueue_timeout() -> None:
    manager = CommandManager(ttl_s=30)
    with pytest.raises(CommandTimeout):
        await manager.enqueue("box01", "status", {}, timeout_s=0.05)


async def test_stale_command_is_dropped() -> None:
    manager = CommandManager(ttl_s=1)
    command = manager.new_command("status", {})
    command["ts"] = int(time.time()) - 10
    await manager._queue("box01").put(command)
    assert await manager.next_command("box01", 0.01) is None


async def test_fresh_command_is_delivered() -> None:
    manager = CommandManager(ttl_s=30)
    command = manager.new_command("status", {})
    await manager._queue("box01").put(command)
    delivered = await manager.next_command("box01", 0.01)
    assert delivered is not None
    assert delivered["id"] == command["id"]


async def test_resolve_unknown_ack_returns_false() -> None:
    manager = CommandManager(ttl_s=30)
    assert manager.resolve_ack("c_missing", "ok", {}) is False


async def test_command_ids_are_unique() -> None:
    manager = CommandManager(ttl_s=30)
    first = manager.new_command("status", {})
    second = manager.new_command("status", {})
    assert first["id"] != second["id"]
    assert first["id"].startswith("c_")


async def test_enqueue_without_ack_returns_command() -> None:
    manager = CommandManager(ttl_s=30)
    command = await manager.enqueue("box01", "status", {}, timeout_s=1.0, wait_for_ack=False)
    assert command["type"] == "status"
    assert command["payload"] == {}
    delivered = await manager.next_command("box01", 0.01)
    assert delivered is not None and delivered["id"] == command["id"]
