from __future__ import annotations

import logging
from dataclasses import dataclass

import httpx

from .config import Settings

log = logging.getLogger(__name__)

SIGHTENGINE_URL = "https://api.sightengine.com/1.0/check.json"


@dataclass
class VisionResult:
    faces: int
    error: str | None = None

    @property
    def ok(self) -> bool:
        return self.error is None


class VisionClient:
    """Face-presence check. Errors are distinct from zero faces."""

    def __init__(self, settings: Settings) -> None:
        self.settings = settings

    async def check(self, image: bytes, mime: str = "image/jpeg") -> VisionResult:
        mode = self.settings.vision_mock
        if mode == "face":
            return VisionResult(faces=1)
        if mode == "no_face":
            return VisionResult(faces=0)
        if mode == "error":
            return VisionResult(faces=0, error="mock_error")

        if not self.settings.sightengine_enabled:
            log.error("vision provider not configured (set SIGHTENGINE_* or VISION_MOCK)")
            return VisionResult(faces=0, error="not_configured")

        # One retry on transport/5xx. Auth errors are not retried.
        last_error = "unknown"
        for attempt in range(2):
            try:
                async with httpx.AsyncClient(timeout=self.settings.vision_timeout_s) as client:
                    response = await client.post(
                        SIGHTENGINE_URL,
                        data={
                            "models": "faces",
                            "api_user": self.settings.sightengine_user,
                            "api_secret": self.settings.sightengine_secret,
                        },
                        files={"media": ("frame.jpg", image, mime)},
                    )
                if response.status_code >= 500:
                    last_error = f"http_{response.status_code}"
                    if attempt == 0:
                        continue
                    return VisionResult(faces=0, error=last_error)
                if response.status_code >= 400:
                    return VisionResult(faces=0, error=f"http_{response.status_code}")

                data = response.json()
                if not isinstance(data, dict):
                    return VisionResult(faces=0, error="bad_response")
                if data.get("status") != "success":
                    error = data.get("error") or {}
                    code = error.get("code") if isinstance(error, dict) else None
                    return VisionResult(faces=0, error=f"api_{code or 'error'}")

                faces = data.get("faces", [])
                if isinstance(faces, dict):
                    # Some Sightengine responses wrap model output as {"value": [...]}.
                    faces = faces.get("value", [])
                if not isinstance(faces, list):
                    return VisionResult(faces=0, error="bad_response")
                return VisionResult(faces=len(faces))
            except (httpx.TimeoutException, httpx.TransportError) as exc:
                last_error = type(exc).__name__.lower()
                if attempt == 0:
                    continue
                return VisionResult(faces=0, error=last_error)
            except ValueError:
                return VisionResult(faces=0, error="bad_json")

        return VisionResult(faces=0, error=last_error)
