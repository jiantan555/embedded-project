#!/usr/bin/env python3
"""Simulated ESP32 board for local development and E2E tests.

It implements the same board semantics as the firmware: PIN generation,
PBKDF2 hashing, NVS-like persistence, single-use, expiry, attempts, lockout,
command dedupe, unlock clamping, and acking. It does not share PIN storage
with the relay.
"""

from __future__ import annotations

import argparse
import asyncio
import hashlib
import hmac
import json
import logging
import os
import secrets
import time
from pathlib import Path
from typing import Any

import httpx

log = logging.getLogger("fake-box")

PBKDF2_ITERATIONS = 10_000
PIN_LEN = 6
DEDUPE_SLOTS = 8


def default_state() -> dict[str, Any]:
    return {
        "pin_hash": "",
        "pin_salt": "",
        "pin_created": 0,
        "pin_expires": 0,
        "pin_used": 0,
        "fail_count": 0,
        "lockout_until": 0,
        "dedupe": [],
    }


class PinStore:
    def __init__(
        self,
        path: Path,
        *,
        max_attempts: int,
        lockout_min: int,
        default_ttl_min: int,
        show_pin: bool,
        pin_file: Path | None,
        telegram_token: str,
        telegram_chat: str,
        box_id: str,
    ) -> None:
        self.path = path
        self.max_attempts = max_attempts
        self.lockout_min = lockout_min
        self.default_ttl_min = default_ttl_min
        self.show_pin = show_pin
        self.pin_file = pin_file
        self.telegram_token = telegram_token
        self.telegram_chat = telegram_chat
        self.box_id = box_id
        self.state = self._load()

    def _load(self) -> dict[str, Any]:
        if not self.path.exists():
            return default_state()
        try:
            data = json.loads(self.path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            log.warning("state file unreadable; starting fresh")
            return default_state()
        state = default_state()
        if isinstance(data, dict):
            state.update({key: data[key] for key in state if key in data})
        return state

    def _save(self) -> None:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        temp = self.path.with_suffix(self.path.suffix + ".tmp")
        temp.write_text(json.dumps(self.state, separators=(",", ":")), encoding="utf-8")
        os.replace(temp, self.path)

    def reset(self) -> None:
        self.state = default_state()
        self._save()

    # --- PIN lifecycle ---
    def issue(self, ttl_min: int | None = None) -> dict[str, Any]:
        ttl = self.default_ttl_min if ttl_min is None else int(ttl_min)
        ttl = max(1, min(1440, ttl))
        pin = str(secrets.randbelow(10**PIN_LEN)).zfill(PIN_LEN)
        salt = secrets.token_bytes(16)
        digest = hashlib.pbkdf2_hmac("sha256", pin.encode(), salt, PBKDF2_ITERATIONS)
        now = int(time.time())
        self.state.update(
            {
                "pin_hash": digest.hex(),
                "pin_salt": salt.hex(),
                "pin_created": now,
                "pin_expires": now + ttl * 60,
                "pin_used": 0,
                "fail_count": 0,
                "lockout_until": 0,
            }
        )
        self._save()
        return {"pin": pin, "ttl_min": ttl, "expires_at": self.state["pin_expires"]}

    def verify(self, candidate: str) -> dict[str, Any]:
        now = int(time.time())
        if not self.state["pin_hash"]:
            return {"pin_ok": False, "locked_out": False, "attempts_left": self.max_attempts}
        if self.state["lockout_until"] > now:
            return {"pin_ok": False, "locked_out": True, "attempts_left": 0}
        if self.state["pin_used"]:
            return {"pin_ok": False, "locked_out": False, "attempts_left": 0}
        if self.state["pin_expires"] > 0 and now > self.state["pin_expires"]:
            return {"pin_ok": False, "locked_out": False, "attempts_left": 0}

        salt = bytes.fromhex(self.state["pin_salt"])
        expected = bytes.fromhex(self.state["pin_hash"])
        actual = hashlib.pbkdf2_hmac("sha256", candidate.encode(), salt, PBKDF2_ITERATIONS)
        if hmac.compare_digest(actual, expected):
            self.state["pin_used"] = 1
            self.state["fail_count"] = 0
            self._save()
            return {"pin_ok": True, "locked_out": False, "attempts_left": self.max_attempts}

        self.state["fail_count"] = int(self.state["fail_count"]) + 1
        if self.state["fail_count"] >= self.max_attempts:
            self.state["fail_count"] = 0
            self.state["lockout_until"] = now + self.lockout_min * 60
            self._save()
            return {"pin_ok": False, "locked_out": True, "attempts_left": 0}
        self._save()
        return {
            "pin_ok": False,
            "locked_out": False,
            "attempts_left": self.max_attempts - int(self.state["fail_count"]),
        }

    def revoke(self) -> None:
        self.state.update({"pin_hash": "", "pin_salt": "", "pin_used": 0})
        self._save()

    def clear_lockout(self) -> None:
        self.state.update({"fail_count": 0, "lockout_until": 0})
        self._save()

    def status(self, uptime_s: int) -> dict[str, Any]:
        now = int(time.time())
        expired = bool(self.state["pin_expires"] > 0 and now > self.state["pin_expires"])
        pin_active = bool(self.state["pin_hash"]) and not self.state["pin_used"] and not expired
        return {
            "pin_active": pin_active,
            "used": bool(self.state["pin_used"]),
            "expired": expired,
            "locked_out": self.state["lockout_until"] > now,
            "time_synced": True,
            "uptime_s": uptime_s,
            "rssi": -55,
        }

    # --- delivery of the plaintext PIN (the one place it leaves the board) ---
    async def deliver_pin(self, pin: str, ttl_min: int) -> None:
        delivered = False
        if self.telegram_token and self.telegram_chat:
            text = (
                f"Parcel box {self.box_id}: delivery PIN {pin} "
                f"(valid {ttl_min} min, single use)."
            )
            try:
                async with httpx.AsyncClient(timeout=10.0) as client:
                    response = await client.post(
                        f"https://api.telegram.org/bot{self.telegram_token}/sendMessage",
                        json={"chat_id": self.telegram_chat, "text": text},
                    )
                delivered = response.status_code < 400
                if not delivered:
                    log.warning("telegram PIN delivery failed: HTTP %s", response.status_code)
            except httpx.HTTPError as exc:
                log.warning("telegram PIN delivery failed: %s", type(exc).__name__)

        if self.pin_file is not None:
            self.pin_file.parent.mkdir(parents=True, exist_ok=True)
            self.pin_file.write_text(pin, encoding="utf-8")
            try:
                os.chmod(self.pin_file, 0o600)
            except OSError:
                pass
            delivered = True
            log.info("PIN written to %s (dev file, 0600)", self.pin_file)

        if self.show_pin:
            print(f"[fake-box] PIN: {pin}", flush=True)
        if not delivered and not self.show_pin:
            log.warning(
                "PIN was not delivered: set --telegram-token/--telegram-chat, --pin-file, or --show-pin"
            )

    # --- dedupe ---
    def seen(self, command_id: str) -> dict[str, Any] | None:
        for item in self.state["dedupe"]:
            if item.get("id") == command_id:
                cached = item.get("ack")
                return cached if isinstance(cached, dict) else None
        return None

    def remember(self, command_id: str, status: str, result: dict[str, Any]) -> None:
        dedupe = [item for item in self.state["dedupe"] if item.get("id") != command_id]
        dedupe.append({"id": command_id, "ack": {"status": status, "result": result}})
        self.state["dedupe"] = dedupe[-DEDUPE_SLOTS:]
        self._save()


class FakeBox:
    def __init__(self, args: argparse.Namespace) -> None:
        self.args = args
        self.base_url = args.base_url.rstrip("/")
        self.box_id = args.box_id
        self.started = time.time()
        self.store = PinStore(
            Path(args.state_file),
            max_attempts=args.max_attempts,
            lockout_min=args.lockout_min,
            default_ttl_min=args.pin_ttl_min,
            show_pin=args.show_pin,
            pin_file=Path(args.pin_file) if args.pin_file else None,
            telegram_token=args.telegram_token,
            telegram_chat=args.telegram_chat,
            box_id=self.box_id,
        )
        self.client = httpx.AsyncClient(
            timeout=httpx.Timeout(35.0, connect=10.0),
            headers={"X-Device-Token": args.device_token},
        )

    async def close(self) -> None:
        await self.client.aclose()

    async def dispatch(self, command: dict[str, Any]) -> dict[str, Any]:
        command_type = command.get("type")
        payload = command.get("payload") or {}
        if command_type == "issue_pin":
            issued = self.store.issue(payload.get("ttl_min"))
            await self.store.deliver_pin(issued["pin"], issued["ttl_min"])
            return {"issued": True, "expires_at": issued["expires_at"]}
        if command_type == "verify_pin":
            return self.store.verify(str(payload.get("pin", "")))
        if command_type in {"unlock", "emergency_unlock"}:
            duration = int(payload.get("duration_ms", 5000))
            duration = max(1000, min(8000, duration))
            label = "EMERGENCY ACTUATION" if command_type == "emergency_unlock" else "actuate"
            log.info("%s for %d ms", label, duration)
            await asyncio.sleep(duration / 1000.0)
            return {"actuated": True, "duration_ms": duration}
        if command_type == "revoke_pin":
            self.store.revoke()
            return {"revoked": True}
        if command_type == "clear_lockout":
            self.store.clear_lockout()
            return {"cleared": True}
        if command_type == "status":
            return self.store.status(int(time.time() - self.started))
        raise ValueError(f"unknown command type: {command_type!r}")

    async def ack(self, command_id: str, status: str, result: dict[str, Any]) -> None:
        envelope = {"command_id": command_id, "status": status, "result": result}
        for attempt in range(5):
            try:
                response = await self.client.post(
                    f"{self.base_url}/api/v1/box/{self.box_id}/ack", json=envelope
                )
                if response.status_code < 400:
                    return
                log.warning("ack failed: HTTP %s (attempt %d)", response.status_code, attempt + 1)
            except httpx.HTTPError as exc:
                log.warning("ack failed: %s (attempt %d)", type(exc).__name__, attempt + 1)
            await asyncio.sleep(min(2**attempt, 8))
        log.error("ack permanently failed for %s", command_id)

    async def run_command(self, command: dict[str, Any]) -> None:
        command_id = str(command.get("id"))
        cached = self.store.seen(command_id)
        if cached is not None:
            log.info("duplicate command %s; acking cached result", command_id)
            await self.ack(
                command_id,
                str(cached.get("status", "ok")),
                cached.get("result") if isinstance(cached.get("result"), dict) else {},
            )
            return
        try:
            result = await self.dispatch(command)
            status = "ok"
        except Exception as exc:
            log.exception("command %s failed", command_id)
            result = {"error": str(exc)}
            status = "error"
        self.store.remember(command_id, status, result)
        await self.ack(command_id, status, result)

    async def poll_once(self) -> bool:
        try:
            response = await self.client.get(
                f"{self.base_url}/api/v1/box/{self.box_id}/commands",
                params={"wait": self.args.poll_wait},
            )
        except httpx.HTTPError as exc:
            log.warning("poll failed: %s", type(exc).__name__)
            await asyncio.sleep(2)
            return False
        if response.status_code == 401:
            log.error("poll rejected: check --device-token")
            await asyncio.sleep(5)
            return False
        if response.status_code >= 400:
            log.warning("poll failed: HTTP %s", response.status_code)
            await asyncio.sleep(2)
            return False
        try:
            payload = response.json()
        except ValueError:
            log.warning("poll returned non-JSON")
            return False
        command = payload.get("command")
        if command:
            log.info("received %s (%s)", command.get("type"), command.get("id"))
            await self.run_command(command)
        return True

    async def run(self) -> None:
        log.info("fake box %s polling %s", self.box_id, self.base_url)
        iterations = self.args.iterations
        count = 0
        try:
            while True:
                await self.poll_once()
                count += 1
                if iterations and count >= iterations:
                    break
        finally:
            await self.close()


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Simulated ESP32 parcel box")
    parser.add_argument("--box-id", default=os.environ.get("BOX_ID", "box01"))
    parser.add_argument("--base-url", default=os.environ.get("API_BASE", "http://localhost:8000"))
    parser.add_argument("--device-token", default=os.environ.get("DEVICE_TOKEN", ""))
    parser.add_argument("--poll-wait", type=int, default=20, choices=range(26))
    parser.add_argument("--iterations", type=int, default=0, help="0 = run forever")
    parser.add_argument("--state-file", default="")
    parser.add_argument("--pin-file", default="")
    parser.add_argument(
        "--show-pin", action="store_true", help="print the PIN to stdout (dev only)"
    )
    parser.add_argument("--reset", action="store_true", help="clear persisted state on startup")
    parser.add_argument("--pin-ttl-min", type=int, default=120)
    parser.add_argument("--max-attempts", type=int, default=3)
    parser.add_argument("--lockout-min", type=int, default=5)
    parser.add_argument("--telegram-token", default=os.environ.get("TELEGRAM_BOT_TOKEN", ""))
    parser.add_argument("--telegram-chat", default=os.environ.get("TELEGRAM_ADMIN_CHAT_ID", ""))
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args()
    if not args.device_token:
        parser.error("--device-token or DEVICE_TOKEN is required")
    if not args.state_file:
        args.state_file = f"data/fake_box_{args.box_id}.json"
    if not args.pin_file:
        args.pin_file = f"data/fake_box_{args.box_id}_pin.txt"
    return args


def main() -> None:
    args = parse_args()
    logging.basicConfig(
        level=logging.DEBUG if args.verbose else logging.INFO,
        format="%(asctime)s %(levelname)s %(name)s: %(message)s",
    )
    box = FakeBox(args)
    if args.reset:
        box.store.reset()
        log.info("state reset")
    try:
        asyncio.run(box.run())
    except KeyboardInterrupt:
        log.info("stopped")


if __name__ == "__main__":
    main()
