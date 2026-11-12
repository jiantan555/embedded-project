from __future__ import annotations

import asyncio
import logging
from contextlib import asynccontextmanager
from pathlib import Path

from fastapi import FastAPI, Request
from fastapi.responses import FileResponse
from fastapi.staticfiles import StaticFiles

from . import admin, api
from .auth import LoginRateLimiter, SessionManager
from .commands import CommandManager
from .config import Settings, get_settings
from .db import Database
from .evidence import EvidenceStore
from .service import BoxService
from .telegram import TelegramClient, TelegramPoller
from .vision import VisionClient

log = logging.getLogger(__name__)

WEB_DIR = Path(__file__).resolve().parents[2] / "web"


def create_app(settings: Settings | None = None) -> FastAPI:
    settings = settings or get_settings()
    settings.ensure_dirs()

    @asynccontextmanager
    async def lifespan(app: FastAPI):
        logging.basicConfig(
            level=logging.INFO,
            format="%(asctime)s %(levelname)s %(name)s: %(message)s",
        )
        db = Database(settings.database_path)
        await db.connect()
        commands = CommandManager(settings.command_ttl_s)
        vision = VisionClient(settings)
        telegram = TelegramClient(settings.telegram_bot_token, settings.telegram_admin_chat_id)
        evidence = EvidenceStore(settings, db)
        service = BoxService(settings, db, commands, vision, telegram, evidence)
        await service.startup()

        app.state.settings = settings
        app.state.db = db
        app.state.commands = commands
        app.state.vision = vision
        app.state.telegram = telegram
        app.state.evidence = evidence
        app.state.service = service
        app.state.sessions = SessionManager(
            settings.session_key, settings.session_hours, settings.cookie_secure
        )
        app.state.login_limiter = LoginRateLimiter(settings.login_attempts_per_5min)

        tasks: list[asyncio.Task] = [
            asyncio.create_task(evidence.prune_loop(), name="evidence-pruner")
        ]
        poller: TelegramPoller | None = None
        if telegram.enabled:
            poller = TelegramPoller(
                telegram,
                service.handle_telegram_command,
                Path(settings.data_dir) / "tg_offset",
            )
            task = poller.start()
            if task is not None:
                tasks.append(task)

        log.info("relay started for box %s", settings.box_id)
        try:
            yield
        finally:
            if poller is not None:
                await poller.stop()
            for task in tasks:
                if not task.done():
                    task.cancel()
            await asyncio.gather(*tasks, return_exceptions=True)
            await db.close()
            log.info("relay stopped")

    app = FastAPI(title="Smart Parcel Box Relay", version="2.1", lifespan=lifespan)
    app.state.settings = settings

    @app.middleware("http")
    async def security_headers(request: Request, call_next):
        response = await call_next(request)
        response.headers.setdefault("X-Content-Type-Options", "nosniff")
        response.headers.setdefault("X-Frame-Options", "DENY")
        response.headers.setdefault("Referrer-Policy", "no-referrer")
        response.headers.setdefault("Permissions-Policy", "camera=(self), microphone=()")
        response.headers.setdefault(
            "Content-Security-Policy",
            "default-src 'self'; img-src 'self' data: blob:; media-src 'self' blob:; "
            "script-src 'self'; style-src 'self' 'unsafe-inline'; connect-src 'self'; "
            "frame-ancestors 'none'; base-uri 'none'; form-action 'self'",
        )
        if request.url.path.startswith("/admin") or request.url.path.startswith("/api/v1/admin"):
            response.headers.setdefault("Cache-Control", "no-store")
        return response

    app.include_router(api.router)
    app.include_router(admin.router)

    @app.get("/healthz", tags=["health"])
    async def healthz(request: Request) -> dict[str, object]:
        service = request.app.state.service
        status = service.last_status or {}
        return {
            "status": "ok",
            "box_online": await service.box_online(),
            "pin_active": bool(status.get("pin_active", False)),
        }

    @app.get("/admin", include_in_schema=False)
    @app.get("/admin/", include_in_schema=False)
    async def admin_page() -> FileResponse:
        return FileResponse(WEB_DIR / "admin.html", media_type="text/html")

    if WEB_DIR.is_dir():
        app.mount("/", StaticFiles(directory=WEB_DIR, html=True), name="web")

    return app


app = create_app()
