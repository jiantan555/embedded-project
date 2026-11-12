from __future__ import annotations

from datetime import datetime, time, timedelta, tzinfo
from zoneinfo import ZoneInfo

from .config import Settings


def display_tz(settings: Settings) -> tzinfo:
    if settings.display_tz:
        return ZoneInfo(settings.display_tz)
    return datetime.now().astimezone().tzinfo or ZoneInfo("UTC")


def today_start(settings: Settings, now: datetime | None = None) -> int:
    tz = display_tz(settings)
    current = now.astimezone(tz) if now is not None else datetime.now(tz)
    return int(datetime.combine(current.date(), time.min, tzinfo=tz).timestamp())


def week_start(settings: Settings, now: datetime | None = None) -> int:
    tz = display_tz(settings)
    current = now.astimezone(tz) if now is not None else datetime.now(tz)
    start = datetime.combine(current.date(), time.min, tzinfo=tz) - timedelta(
        days=current.weekday()
    )
    return int(start.timestamp())


def series_start(settings: Settings, days: int = 14, now: datetime | None = None) -> int:
    tz = display_tz(settings)
    current = now.astimezone(tz) if now is not None else datetime.now(tz)
    start = datetime.combine(current.date(), time.min, tzinfo=tz) - timedelta(days=days - 1)
    return int(start.timestamp())
