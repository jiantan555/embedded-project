from __future__ import annotations

import secrets as pysecrets
import time
from collections import deque
from dataclasses import dataclass
from typing import Any

from fastapi import HTTPException, Request, Response
from itsdangerous import BadSignature, SignatureExpired, URLSafeTimedSerializer

from .config import Settings, constant_time_equal

COOKIE_NAME = "box_admin_session"


@dataclass
class AdminIdentity:
    method: str  # "session" | "bearer"
    csrf: str | None = None
    payload: dict[str, Any] | None = None
    ip: str = ""


class SessionManager:
    def __init__(self, secret: str, hours: int, cookie_secure: bool) -> None:
        self.serializer = URLSafeTimedSerializer(secret, salt="smartbox-admin-session")
        self.max_age = max(1, hours) * 3600
        self.cookie_secure = cookie_secure

    def issue(self, response: Response) -> dict[str, Any]:
        csrf = pysecrets.token_urlsafe(32)
        payload = {"sub": "admin", "csrf": csrf, "iat": int(time.time())}
        token = self.serializer.dumps(payload)
        response.set_cookie(
            COOKIE_NAME,
            token,
            max_age=self.max_age,
            httponly=True,
            secure=self.cookie_secure,
            samesite="strict",
            path="/",
        )
        return payload

    def read(self, request: Request) -> dict[str, Any] | None:
        token = request.cookies.get(COOKIE_NAME)
        if not token:
            return None
        try:
            payload = self.serializer.loads(token, max_age=self.max_age)
        except (BadSignature, SignatureExpired):
            return None
        if not isinstance(payload, dict) or payload.get("sub") != "admin":
            return None
        return payload

    def clear(self, response: Response) -> None:
        response.delete_cookie(COOKIE_NAME, path="/")


class LoginRateLimiter:
    def __init__(self, limit: int = 5, window_s: int = 300) -> None:
        self.limit = limit
        self.window_s = window_s
        self._hits: dict[str, deque[float]] = {}

    def allow(self, key: str) -> bool:
        now = time.monotonic()
        hits = self._hits.setdefault(key, deque())
        while hits and now - hits[0] > self.window_s:
            hits.popleft()
        if len(hits) >= self.limit:
            return False
        hits.append(now)
        return True

    def reset(self, key: str) -> None:
        self._hits.pop(key, None)


def client_ip(request: Request) -> str:
    forwarded = request.headers.get("x-forwarded-for", "")
    if forwarded:
        return forwarded.split(",", 1)[0].strip()[:64]
    if request.client is not None:
        return request.client.host[:64]
    return "unknown"


def identity_from_request(request: Request) -> AdminIdentity | None:
    settings: Settings = request.app.state.settings
    sessions: SessionManager = request.app.state.sessions

    authorization = request.headers.get("authorization", "")
    if authorization.lower().startswith("bearer "):
        token = authorization[7:].strip()
        if token and constant_time_equal(token, settings.admin_token):
            return AdminIdentity(method="bearer", ip=client_ip(request))

    payload = sessions.read(request)
    if payload is not None:
        return AdminIdentity(
            method="session", csrf=payload.get("csrf"), payload=payload, ip=client_ip(request)
        )
    return None


async def require_admin(request: Request) -> AdminIdentity:
    identity = identity_from_request(request)
    if identity is None:
        raise HTTPException(status_code=401, detail="authentication required")
    return identity


def require_csrf(request: Request, identity: AdminIdentity) -> None:
    if identity.method != "session":
        return
    token = request.headers.get("x-csrf-token", "")
    if not token or not constant_time_equal(token, identity.csrf or ""):
        raise HTTPException(status_code=403, detail="invalid csrf token")
