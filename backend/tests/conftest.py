from __future__ import annotations

import os

# Keep the module-level default app from touching a real deployment config
# when tests import app.main.
os.environ.setdefault("ADMIN_TOKEN", "test-admin-token")
os.environ.setdefault("DEVICE_TOKEN", "test-device-token")
os.environ.setdefault("DATABASE_PATH", "/tmp/opencode/test-default.db")
os.environ.setdefault("DATA_DIR", "/tmp/opencode/test-data")
os.environ.setdefault("EVIDENCE_DIR", "/tmp/opencode/test-evidence")
os.environ.setdefault("EVIDENCE_MODE", "success_and_security")
os.environ.setdefault("DISPLAY_TZ", "UTC")
os.environ.setdefault("VISION_MOCK", "face")
os.environ.setdefault("ALLOW_EMERGENCY_OPEN", "false")

from collections.abc import AsyncIterator
from contextlib import asynccontextmanager
from pathlib import Path
from typing import Any

import pytest
from app.config import Settings
from app.main import create_app
from httpx import ASGITransport, AsyncClient


def make_settings(tmp_path: Path, **overrides: Any) -> Settings:
    values: dict[str, Any] = {
        "admin_token": "test-admin-token",
        "device_token": "test-device-token",
        "box_id": "box01",
        "vision_mock": "face",
        "allow_emergency_open": True,
        "database_path": tmp_path / "test.db",
        "data_dir": tmp_path,
        "evidence_dir": tmp_path / "evidence",
        "evidence_mode": "success_and_security",
        "display_tz": "UTC",
        "command_ttl_s": 30,
        "verify_timeout_s": 1.0,
        "unlock_timeout_s": 1.0,
        "issue_timeout_s": 1.0,
        "online_window_s": 60,
        "cookie_secure": False,
        "session_hours": 1,
        "pin_ttl_min": 60,
    }
    values.update(overrides)
    return Settings(_env_file=None, **values)


@pytest.fixture
def app_runner(tmp_path: Path):
    """Return an async context manager that boots a fresh app + client."""

    @asynccontextmanager
    async def _run(**overrides: Any) -> AsyncIterator[tuple[Any, AsyncClient]]:
        settings = make_settings(tmp_path, **overrides)
        app = create_app(settings)
        async with app.router.lifespan_context(app):
            transport = ASGITransport(app=app)
            async with AsyncClient(transport=transport, base_url="http://testserver") as client:
                yield app, client

    return _run


@pytest.fixture
def anyio_backend() -> str:
    return "asyncio"
