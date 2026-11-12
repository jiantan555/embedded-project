from __future__ import annotations

import hashlib
import hmac
from functools import lru_cache
from pathlib import Path
from typing import Literal

from pydantic import field_validator
from pydantic_settings import BaseSettings, SettingsConfigDict


class Settings(BaseSettings):
    """Runtime configuration. Secrets live only in .env (gitignored)."""

    model_config = SettingsConfigDict(
        env_file=(".env", "backend/.env"),
        env_file_encoding="utf-8",
        extra="ignore",
        case_sensitive=False,
    )

    # --- core ---
    box_id: str = "box01"
    admin_token: str
    device_token: str

    # --- Telegram ---
    telegram_bot_token: str = ""
    telegram_admin_chat_id: str = ""

    # --- vision ---
    vision_provider: str = "sightengine"
    sightengine_user: str = ""
    sightengine_secret: str = ""
    vision_mock: Literal["off", "face", "no_face", "error"] = "off"
    vision_timeout_s: float = 8.0

    # --- timeouts / safety ---
    verify_timeout_s: float = 15.0
    unlock_timeout_s: float = 15.0
    issue_timeout_s: float = 20.0
    command_ttl_s: int = 60
    unlock_default_ms: int = 5000
    unlock_min_ms: int = 1000
    unlock_max_ms: int = 8000
    pin_ttl_min: int = 120
    online_window_s: int = 60

    # --- evidence ---
    evidence_mode: Literal["off", "all", "success_and_security"] = "success_and_security"
    evidence_dir: Path = Path("data/evidence")
    evidence_retention_days: int = 7
    evidence_max_mb: int = 500

    # --- admin dashboard ---
    allow_emergency_open: bool = False
    face_override_minutes: int = 15
    session_secret: str = ""
    session_hours: int = 12
    cookie_secure: bool = False
    display_tz: str = ""
    emergency_per_5min: int = 1
    emergency_per_hour: int = 3
    login_attempts_per_5min: int = 5

    # --- storage ---
    data_dir: Path = Path("data")
    database_path: Path = Path("data/smartbox.db")

    # --- web ---
    max_image_bytes: int = 5 * 1024 * 1024

    @field_validator("box_id")
    @classmethod
    def _box_id_ok(cls, value: str) -> str:
        value = value.strip()
        if not value or not all(c.isalnum() or c in "-_" for c in value):
            raise ValueError("BOX_ID must be non-empty and use only letters, digits, '-' or '_'")
        return value

    @property
    def session_key(self) -> str:
        if self.session_secret:
            return self.session_secret
        # Derive a stable key from the admin secret so a demo works without
        # a fourth required variable. Set SESSION_SECRET in production.
        return hashlib.sha256(f"session:{self.admin_token}".encode()).hexdigest()

    def clamp_duration(self, duration_ms: int | None) -> int:
        value = self.unlock_default_ms if duration_ms is None else int(duration_ms)
        return max(self.unlock_min_ms, min(self.unlock_max_ms, value))

    @property
    def database_file(self) -> Path:
        return Path(self.database_path)

    def ensure_dirs(self) -> None:
        Path(self.data_dir).mkdir(parents=True, exist_ok=True)
        Path(self.evidence_dir).mkdir(parents=True, exist_ok=True)
        self.database_file.parent.mkdir(parents=True, exist_ok=True)

    @property
    def telegram_enabled(self) -> bool:
        return bool(self.telegram_bot_token and self.telegram_admin_chat_id)

    @property
    def sightengine_enabled(self) -> bool:
        return bool(self.sightengine_user and self.sightengine_secret)


@lru_cache
def get_settings() -> Settings:
    return Settings()  # type: ignore[call-arg]


def constant_time_equal(left: str, right: str) -> bool:
    return hmac.compare_digest(left.encode("utf-8"), right.encode("utf-8"))
