from __future__ import annotations

import importlib.util
import time
from pathlib import Path
from types import ModuleType


def load_fake_box() -> ModuleType:
    path = Path(__file__).resolve().parents[2] / "scripts" / "fake_box.py"
    spec = importlib.util.spec_from_file_location("fake_box_under_test", path)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


fake_box = load_fake_box()


def make_store(tmp_path: Path, **overrides):
    values = {
        "max_attempts": 3,
        "lockout_min": 5,
        "default_ttl_min": 60,
        "show_pin": False,
        "pin_file": None,
        "telegram_token": "",
        "telegram_chat": "",
        "box_id": "box01",
    }
    values.update(overrides)
    return fake_box.PinStore(tmp_path / "state.json", **values)


def test_issue_generates_six_digits(tmp_path: Path) -> None:
    store = make_store(tmp_path)
    issued = store.issue(ttl_min=5)
    assert len(issued["pin"]) == 6
    assert issued["pin"].isdigit()
    assert issued["expires_at"] > int(time.time())
    assert store.state["pin_hash"]
    assert store.state["pin_salt"]


def test_verify_success_is_single_use(tmp_path: Path) -> None:
    store = make_store(tmp_path)
    pin = store.issue()["pin"]
    assert store.verify(pin)["pin_ok"] is True
    assert store.verify(pin)["pin_ok"] is False
    assert store.state["pin_used"] == 1


def test_wrong_pin_lockout_and_clear(tmp_path: Path) -> None:
    store = make_store(tmp_path, max_attempts=3, lockout_min=5)
    pin = store.issue()["pin"]
    assert store.verify("000000") == {"pin_ok": False, "locked_out": False, "attempts_left": 2}
    assert store.verify("000001") == {"pin_ok": False, "locked_out": False, "attempts_left": 1}
    assert store.verify("000002") == {"pin_ok": False, "locked_out": True, "attempts_left": 0}
    assert store.verify(pin)["locked_out"] is True
    store.clear_lockout()
    assert store.verify(pin)["pin_ok"] is True


def test_revoke_invalidates_pin(tmp_path: Path) -> None:
    store = make_store(tmp_path)
    pin = store.issue()["pin"]
    store.revoke()
    assert store.verify(pin)["pin_ok"] is False
    assert store.state["pin_hash"] == ""


def test_expired_pin_is_rejected(tmp_path: Path) -> None:
    store = make_store(tmp_path)
    pin = store.issue(ttl_min=5)["pin"]
    store.state["pin_expires"] = int(time.time()) - 1
    store._save()
    assert store.verify(pin)["pin_ok"] is False


def test_state_persists_across_restart(tmp_path: Path) -> None:
    first = make_store(tmp_path)
    pin = first.issue()["pin"]
    second = make_store(tmp_path)
    assert second.verify(pin)["pin_ok"] is True


def test_dedupe_ring_round_trip(tmp_path: Path) -> None:
    store = make_store(tmp_path)
    assert store.seen("c_1") is None
    store.remember("c_1", "ok", {"actuated": True})
    assert store.seen("c_1") == {"status": "ok", "result": {"actuated": True}}
    for index in range(10):
        store.remember(f"c_extra_{index}", "ok", {})
    assert store.seen("c_1") is None
    assert len(store.state["dedupe"]) == fake_box.DEDUPE_SLOTS


def test_status_flags(tmp_path: Path) -> None:
    store = make_store(tmp_path)
    status = store.status(uptime_s=42)
    assert status["pin_active"] is False
    assert status["time_synced"] is True
    assert status["uptime_s"] == 42
    pin = store.issue()["pin"]
    assert store.status(uptime_s=43)["pin_active"] is True
    assert store.verify(pin)["pin_ok"] is True
    status = store.status(uptime_s=44)
    assert status["used"] is True
    assert status["pin_active"] is False


def test_issue_replaces_previous_pin(tmp_path: Path) -> None:
    store = make_store(tmp_path)
    first = store.issue()["pin"]
    second = store.issue()["pin"]
    assert store.verify(first)["pin_ok"] is False
    assert store.verify(second)["pin_ok"] is True
