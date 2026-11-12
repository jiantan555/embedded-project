from __future__ import annotations

import asyncio
import logging
from pathlib import Path
from typing import Any

from fastapi import APIRouter, Depends, HTTPException, Query, Request, Response
from fastapi.responses import FileResponse, JSONResponse
from pydantic import BaseModel, Field

from .auth import (
    AdminIdentity,
    client_ip,
    identity_from_request,
    require_admin,
    require_csrf,
)
from .config import Settings, constant_time_equal
from .service import BoxError, BoxService, compute_stats

log = logging.getLogger(__name__)

router = APIRouter(prefix="/api/v1/admin", tags=["admin"])


class LoginIn(BaseModel):
    token: str = Field(min_length=1, max_length=512)


class IssuePinIn(BaseModel):
    ttl_min: int | None = Field(default=None, ge=1, le=1440)


class FaceOverrideIn(BaseModel):
    enabled: bool = True
    minutes: int | None = Field(default=None, ge=1, le=60)


class EmergencyOpenIn(BaseModel):
    confirm: str = Field(min_length=1, max_length=16)
    reason: str = Field(min_length=1, max_length=200)


def settings_of(request: Request) -> Settings:
    return request.app.state.settings


def service_of(request: Request) -> BoxService:
    return request.app.state.service


def _error(exc: BoxError) -> JSONResponse:
    return JSONResponse(
        status_code=exc.status_code,
        content={"success": False, "reason": exc.reason, "message": exc.message},
    )


@router.post("/login")
async def login(payload: LoginIn, request: Request, response: Response) -> dict[str, Any]:
    settings = settings_of(request)
    limiter = request.app.state.login_limiter
    ip = client_ip(request)
    if not limiter.allow(ip):
        raise HTTPException(status_code=429, detail="too many login attempts")
    if not constant_time_equal(payload.token, settings.admin_token):
        await service_of(request).log_event("admin_login_failed", {"ip": ip})
        raise HTTPException(status_code=401, detail="invalid token")
    limiter.reset(ip)
    session = request.app.state.sessions.issue(response)
    await service_of(request).log_event("admin_login", {"ip": ip, "method": "session"})
    return {
        "success": True,
        "csrf": session["csrf"],
        "box_id": settings.box_id,
        "allow_emergency_open": settings.allow_emergency_open,
    }


@router.post("/logout")
async def logout(request: Request, response: Response) -> dict[str, Any]:
    identity = identity_from_request(request)
    if identity is not None:
        require_csrf(request, identity)
    request.app.state.sessions.clear(response)
    if identity is not None:
        await service_of(request).log_event(
            "admin_logout", {"ip": identity.ip, "method": identity.method}
        )
    return {"success": True}


@router.get("/session")
async def session(request: Request) -> dict[str, Any]:
    settings = settings_of(request)
    identity = identity_from_request(request)
    if identity is None:
        return {"authenticated": False, "box_id": settings.box_id}
    return {
        "authenticated": True,
        "method": identity.method,
        "csrf": identity.csrf,
        "box_id": settings.box_id,
        "allow_emergency_open": settings.allow_emergency_open,
    }


@router.get("/stats")
async def stats(request: Request, _: AdminIdentity = Depends(require_admin)) -> dict[str, Any]:
    return {
        "success": True,
        "stats": await compute_stats(service_of(request).db, settings_of(request)),
    }


@router.get("/status")
async def box_status(request: Request, _: AdminIdentity = Depends(require_admin)) -> dict[str, Any]:
    service = service_of(request)
    settings = settings_of(request)
    status: dict[str, Any] | None = None
    try:
        status = await asyncio.wait_for(service.status(timeout_s=4.0), timeout=5.0)
    except (TimeoutError, BoxError):
        status = None
    return {
        "success": True,
        "online": await service.box_online(),
        "last_seen": await service.db.last_seen(settings.box_id),
        "status": status,
        "last_known": service.last_status,
        "face_override_until": await service.face_override_until(),
        "allow_emergency_open": settings.allow_emergency_open,
        "box_id": settings.box_id,
    }


@router.get("/events")
async def events(
    request: Request,
    limit: int = Query(default=50, ge=1, le=200),
    before: int | None = Query(default=None),
    type: str | None = Query(default=None, max_length=64),
    _: AdminIdentity = Depends(require_admin),
) -> dict[str, Any]:
    service = service_of(request)
    rows = await service.db.list_events(
        limit=limit, before_ts=before, event_type=type, box_id=service.settings.box_id
    )
    next_before = rows[-1]["ts"] if len(rows) == limit else None
    return {"success": True, "events": rows, "next_before": next_before}


@router.get("/evidence")
async def evidence_list(
    request: Request,
    limit: int = Query(default=24, ge=1, le=100),
    before: int | None = Query(default=None),
    outcome: str | None = Query(default=None, max_length=32),
    _: AdminIdentity = Depends(require_admin),
) -> dict[str, Any]:
    service = service_of(request)
    rows = await service.db.list_evidence(limit=limit, before_ts=before, outcome=outcome)
    items = [
        {
            "id": row["id"],
            "ts": row["ts"],
            "outcome": row["outcome"],
            "bytes": row["bytes"],
            "mime": row["mime"],
            "url": f"/api/v1/admin/evidence/{row['id']}",
        }
        for row in rows
    ]
    next_before = rows[-1]["ts"] if len(rows) == limit else None
    return {"success": True, "evidence": items, "next_before": next_before}


@router.get("/evidence/{evidence_id}")
async def evidence_image(
    request: Request, evidence_id: str, _: AdminIdentity = Depends(require_admin)
) -> FileResponse:
    service = service_of(request)
    row = await service.db.get_evidence(evidence_id)
    if row is None:
        raise HTTPException(status_code=404, detail="not found")
    path: Path | None = service.evidence.absolute_path(row["path"])
    if path is None or not path.is_file():
        raise HTTPException(status_code=404, detail="not found")
    return FileResponse(
        path,
        media_type=row["mime"],
        headers={
            "Cache-Control": "no-store",
            "Content-Disposition": "inline",
            "X-Content-Type-Options": "nosniff",
        },
    )


@router.post("/issue-pin")
async def issue_pin(
    request: Request,
    payload: IssuePinIn | None = None,
    identity: AdminIdentity = Depends(require_admin),
) -> JSONResponse:
    require_csrf(request, identity)
    service = service_of(request)
    try:
        result = await service.issue_pin(
            payload.ttl_min if payload else None, actor=f"http:{identity.ip}"
        )
    except BoxError as exc:
        return _error(exc)
    return JSONResponse(
        status_code=200,
        content={
            "success": True,
            "result": result,
            "message": "New PIN sent by the board to Telegram.",
        },
    )


@router.post("/revoke-pin")
async def revoke_pin(
    request: Request, identity: AdminIdentity = Depends(require_admin)
) -> JSONResponse:
    require_csrf(request, identity)
    try:
        result = await service_of(request).revoke_pin(actor=f"http:{identity.ip}")
    except BoxError as exc:
        return _error(exc)
    return JSONResponse(status_code=200, content={"success": True, "result": result})


@router.post("/clear-lockout")
async def clear_lockout(
    request: Request, identity: AdminIdentity = Depends(require_admin)
) -> JSONResponse:
    require_csrf(request, identity)
    try:
        result = await service_of(request).clear_lockout(actor=f"http:{identity.ip}")
    except BoxError as exc:
        return _error(exc)
    return JSONResponse(status_code=200, content={"success": True, "result": result})


@router.post("/face-override")
async def face_override(
    request: Request,
    payload: FaceOverrideIn,
    identity: AdminIdentity = Depends(require_admin),
) -> JSONResponse:
    require_csrf(request, identity)
    try:
        result = await service_of(request).set_face_override(
            enabled=payload.enabled,
            minutes=payload.minutes,
            actor=f"http:{identity.ip}",
            ip=identity.ip,
        )
    except BoxError as exc:
        return _error(exc)
    return JSONResponse(status_code=200, content={"success": True, "result": result})


@router.post("/emergency-open")
async def emergency_open(
    request: Request,
    payload: EmergencyOpenIn,
    identity: AdminIdentity = Depends(require_admin),
) -> JSONResponse:
    require_csrf(request, identity)
    if payload.confirm != "OPEN":
        return JSONResponse(
            status_code=400,
            content={
                "success": False,
                "reason": "CONFIRM_REQUIRED",
                "message": 'type "OPEN" to confirm',
            },
        )
    try:
        result = await service_of(request).emergency_unlock(
            reason=payload.reason, actor=f"http:{identity.ip}", ip=identity.ip
        )
    except BoxError as exc:
        return _error(exc)
    return JSONResponse(status_code=200, content={"success": True, "result": result})
