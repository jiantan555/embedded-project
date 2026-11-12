from __future__ import annotations

import logging
import time
from typing import Any, Literal

from fastapi import (
    APIRouter,
    Depends,
    File,
    Form,
    HTTPException,
    Query,
    Request,
    UploadFile,
)
from fastapi.responses import JSONResponse
from pydantic import BaseModel, Field

from .auth import client_ip
from .config import Settings, constant_time_equal
from .service import BoxError, BoxService

log = logging.getLogger(__name__)

router = APIRouter(prefix="/api/v1", tags=["device", "courier"])

ALLOWED_MIME = {"image/jpeg", "image/jpg", "image/png", "image/webp"}


class AckIn(BaseModel):
    command_id: str = Field(min_length=1, max_length=128)
    status: Literal["ok", "error"]
    result: dict[str, Any] | None = None


def service_of(request: Request) -> BoxService:
    return request.app.state.service


def settings_of(request: Request) -> Settings:
    return request.app.state.settings


async def require_device(request: Request, box_id: str) -> None:
    settings = settings_of(request)
    if box_id != settings.box_id:
        raise HTTPException(status_code=404, detail="unknown box")
    token = request.headers.get("x-device-token", "")
    if not token or not constant_time_equal(token, settings.device_token):
        raise HTTPException(status_code=401, detail="invalid device token")


@router.get("/box/{box_id}/commands")
async def get_commands(
    request: Request,
    box_id: str,
    wait: int = Query(default=20, ge=0, le=25),
    _: None = Depends(require_device),
) -> dict[str, Any]:
    service = service_of(request)
    await service.db.touch_device(box_id)
    command = await service.commands.next_command(box_id, wait)
    return {"server_time": int(time.time()), "command": command}


@router.post("/box/{box_id}/ack")
async def post_ack(
    request: Request,
    box_id: str,
    payload: AckIn,
    _: None = Depends(require_device),
) -> dict[str, Any]:
    service = service_of(request)
    inserted = await service.db.record_ack(
        payload.command_id, box_id, payload.status, payload.result
    )
    resolved = service.commands.resolve_ack(payload.command_id, payload.status, payload.result)
    if payload.status == "error":
        await service.log_event(
            "board_error",
            {"command_id": payload.command_id, "result": payload.result or {}},
        )
    return {"ok": True, "duplicate": not inserted, "resolved": resolved}


@router.post("/unlock-request")
async def unlock_request(
    request: Request,
    pin: str = Form(...),
    image: UploadFile = File(...),
) -> JSONResponse:
    service = service_of(request)
    settings = settings_of(request)

    mime = (image.content_type or "").lower()
    if mime not in ALLOWED_MIME:
        return JSONResponse(status_code=400, content={"success": False, "reason": "BAD_REQUEST"})
    contents = await image.read(settings.max_image_bytes + 1)
    if not contents or len(contents) > settings.max_image_bytes:
        return JSONResponse(status_code=400, content={"success": False, "reason": "BAD_REQUEST"})

    try:
        result = await service.unlock_request(pin, contents, mime, ip=client_ip(request))
    except BoxError as exc:
        return JSONResponse(
            status_code=exc.status_code,
            content={"success": False, "reason": exc.reason, "message": exc.message},
        )
    return JSONResponse(
        status_code=200,
        content={
            "success": True,
            "command_id": result["command_id"],
            "box_acked": bool(result.get("box_acked")),
            "duration_ms": result.get("duration_ms"),
        },
    )


@router.get("/healthz", tags=["health"])
async def healthz(request: Request) -> dict[str, Any]:
    service = service_of(request)
    status = service.last_status or {}
    return {
        "status": "ok",
        "box_online": await service.box_online(),
        "pin_active": bool(status.get("pin_active", False)),
    }
