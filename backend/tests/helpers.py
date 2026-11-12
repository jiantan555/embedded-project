from __future__ import annotations

import asyncio
import base64
import time
from typing import Any

from httpx import AsyncClient

# A valid 1x1 JPEG; enough for the relay's content-type/size checks.
JPEG = base64.b64decode(
    "/9j/4AAQSkZJRgABAQEAYABgAAD/2wBDAP//////////////////////////////////////////////////////////////////////////////////////2wBDAf//////////////////////////////////////////////////////////////////////////////////////wAARCAABAAEDASIAAhEBAxEB/8QAFQABAQAAAAAAAAAAAAAAAAAAAAX/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/9oADAMBAAIQAxAAAAF//8QAFBABAAAAAAAAAAAAAAAAAAAAAP/aAAgBAQABBQJ//8QAFBEBAAAAAAAAAAAAAAAAAAAAAP/aAAgBAwEBPwF//8QAFBEBAAAAAAAAAAAAAAAAAAAAAP/aAAgBAgEBPwF//8QAFBABAAAAAAAAAAAAAAAAAAAAAP/aAAgBAQAGPwJ//8QAFBABAAAAAAAAAAAAAAAAAAAAAP/aAAgBAQABPyF//9oADAMBAAIAAwAAABD/xAAUEQEAAAAAAAAAAAAAAAAAAAAA/9oACAEDAQE/EB//xAAUEQEAAAAAAAAAAAAAAAAAAAAA/9oACAECAQE/EB//xAAUEAEAAAAAAAAAAAAAAAAAAAAA/9oACAEBAAE/EB//2Q=="
)


class BoardHarness:
    """Minimal deterministic board used by the API tests.

    Board PIN generation/hashing is covered separately in test_pin_store.py;
    this harness exists to drive the relay's command/ack flow.
    """

    def __init__(self, pin: str = "123456") -> None:
        self.pin = pin
        self.used = False
        self.locked = False
        self.fails = 0
        self.max_attempts = 3
        self.issued = 0

    def handle(self, command: dict[str, Any]) -> tuple[str, dict[str, Any]]:
        command_type = command.get("type")
        payload = command.get("payload") or {}
        if command_type == "issue_pin":
            self.issued += 1
            self.used = False
            self.locked = False
            self.fails = 0
            return "ok", {"issued": True, "expires_at": int(time.time()) + 3600}
        if command_type == "verify_pin":
            candidate = str(payload.get("pin", ""))
            if self.locked:
                return "ok", {"pin_ok": False, "locked_out": True, "attempts_left": 0}
            if self.used:
                return "ok", {"pin_ok": False, "locked_out": False, "attempts_left": 0}
            if candidate == self.pin:
                self.used = True
                return "ok", {
                    "pin_ok": True,
                    "locked_out": False,
                    "attempts_left": self.max_attempts,
                }
            self.fails += 1
            if self.fails >= self.max_attempts:
                self.fails = 0
                self.locked = True
                return "ok", {"pin_ok": False, "locked_out": True, "attempts_left": 0}
            return "ok", {
                "pin_ok": False,
                "locked_out": False,
                "attempts_left": self.max_attempts - self.fails,
            }
        if command_type in {"unlock", "emergency_unlock"}:
            duration = max(1000, min(8000, int(payload.get("duration_ms", 5000))))
            return "ok", {"actuated": True, "duration_ms": duration}
        if command_type == "revoke_pin":
            self.used = True
            return "ok", {"revoked": True}
        if command_type == "clear_lockout":
            self.locked = False
            self.fails = 0
            return "ok", {"cleared": True}
        if command_type == "status":
            return "ok", {
                "pin_active": bool(self.pin) and not self.used,
                "used": self.used,
                "expired": False,
                "locked_out": self.locked,
                "time_synced": True,
                "uptime_s": 12,
                "rssi": -55,
            }
        return "error", {"error": f"unknown command {command_type!r}"}


async def start_board(app: Any) -> tuple[BoardHarness, asyncio.Event, asyncio.Task]:
    harness = BoardHarness()
    stop = asyncio.Event()
    box_id = app.state.settings.box_id

    async def loop() -> None:
        while not stop.is_set():
            command = await app.state.commands.next_command(box_id, 0.05)
            if command is None:
                continue
            status, result = harness.handle(command)
            await app.state.db.record_ack(command["id"], box_id, status, result)
            app.state.commands.resolve_ack(command["id"], status, result)

    task = asyncio.create_task(loop())
    await app.state.db.touch_device(box_id)
    return harness, stop, task


async def stop_board(stop: asyncio.Event, task: asyncio.Task) -> None:
    stop.set()
    task.cancel()
    await asyncio.gather(task, return_exceptions=True)


async def login(client: AsyncClient, token: str = "test-admin-token") -> str:
    response = await client.post("/api/v1/admin/login", json={"token": token})
    assert response.status_code == 200, response.text
    return response.json()["csrf"]


def csrf_headers(csrf: str) -> dict[str, str]:
    return {"X-CSRF-Token": csrf}


async def issue_pin(client: AsyncClient, csrf: str) -> Any:
    return await client.post("/api/v1/admin/issue-pin", json={}, headers=csrf_headers(csrf))


async def unlock(client: AsyncClient, pin: str, image: bytes = JPEG) -> Any:
    return await client.post(
        "/api/v1/unlock-request",
        data={"pin": pin},
        files={"image": ("frame.jpg", image, "image/jpeg")},
    )
