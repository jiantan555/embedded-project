from __future__ import annotations

import time
from pathlib import Path

import helpers
from app.timeutil import today_start, week_start
from helpers import JPEG, issue_pin, login, unlock


async def test_healthz(app_runner) -> None:
    async with app_runner() as (_app, client):
        response = await client.get("/healthz")
        assert response.status_code == 200
        body = response.json()
        assert body["status"] == "ok"
        assert body["box_online"] is False
        api_response = await client.get("/api/v1/healthz")
        assert api_response.status_code == 200


async def test_device_token_is_required(app_runner) -> None:
    async with app_runner() as (_app, client):
        response = await client.get("/api/v1/box/box01/commands?wait=0")
        assert response.status_code == 401
        response = await client.get(
            "/api/v1/box/box01/commands?wait=0", headers={"X-Device-Token": "wrong"}
        )
        assert response.status_code == 401
        response = await client.get(
            "/api/v1/box/box01/commands?wait=0",
            headers={"X-Device-Token": "test-device-token"},
        )
        assert response.status_code == 200
        assert response.json()["command"] is None

        ack = {"command_id": "c_test", "status": "ok", "result": {"actuated": True}}
        response = await client.post(
            "/api/v1/box/box01/ack", json=ack, headers={"X-Device-Token": "wrong"}
        )
        assert response.status_code == 401
        response = await client.post(
            "/api/v1/box/box01/ack",
            json=ack,
            headers={"X-Device-Token": "test-device-token"},
        )
        assert response.status_code == 200
        assert response.json()["duplicate"] is False
        response = await client.post(
            "/api/v1/box/box01/ack",
            json=ack,
            headers={"X-Device-Token": "test-device-token"},
        )
        assert response.json()["duplicate"] is True


async def test_admin_login_and_csrf(app_runner) -> None:
    async with app_runner() as (_app, client):
        response = await client.post("/api/v1/admin/login", json={"token": "wrong"})
        assert response.status_code == 401
        csrf = await login(client)
        assert csrf
        session = (await client.get("/api/v1/admin/session")).json()
        assert session["authenticated"] is True
        assert session["csrf"] == csrf
        # CSRF is enforced for cookie sessions.
        response = await client.post("/api/v1/admin/issue-pin", json={})
        assert response.status_code == 403
        # Logout clears the cookie.
        response = await client.post(
            "/api/v1/admin/logout", json={}, headers=helpers.csrf_headers(csrf)
        )
        assert response.status_code == 200
        assert (await client.get("/api/v1/admin/session")).json()["authenticated"] is False


async def test_full_unlock_flow_and_evidence(app_runner) -> None:
    async with app_runner() as (app, client):
        harness, stop, task = await helpers.start_board(app)
        try:
            csrf = await login(client)
            response = await issue_pin(client, csrf)
            assert response.status_code == 200
            assert harness.issued == 1

            response = await unlock(client, "123456")
            assert response.status_code == 200
            body = response.json()
            assert body["success"] is True
            assert body["box_acked"] is True
            assert body["duration_ms"] == 5000

            stats = (await client.get("/api/v1/admin/stats")).json()["stats"]
            assert stats["opens_today"] == 1
            assert stats["opens_week"] == 1
            assert stats["last_unlock_ts"] is not None

            evidence = (await client.get("/api/v1/admin/evidence")).json()["evidence"]
            assert len(evidence) == 1
            assert evidence[0]["outcome"] == "success"
            image = await client.get(evidence[0]["url"])
            assert image.status_code == 200
            assert image.content == JPEG
            assert image.headers["cache-control"] == "no-store"

            client.cookies.clear()
            assert (await client.get(evidence[0]["url"])).status_code == 401
        finally:
            await helpers.stop_board(stop, task)


async def test_wrong_pin_lockout_and_clear(app_runner) -> None:
    async with app_runner() as (app, client):
        _harness, stop, task = await helpers.start_board(app)
        try:
            csrf = await login(client)
            await issue_pin(client, csrf)
            assert (await unlock(client, "000000")).status_code == 200
            assert (await unlock(client, "000001")).status_code == 200
            assert (await unlock(client, "000002")).status_code == 429
            assert (await unlock(client, "123456")).status_code == 429

            response = await client.post(
                "/api/v1/admin/clear-lockout", json={}, headers=helpers.csrf_headers(csrf)
            )
            assert response.status_code == 200
            assert (await unlock(client, "123456")).status_code == 200

            stats = (await client.get("/api/v1/admin/stats")).json()["stats"]
            assert stats["failed_7d"] >= 4
            assert stats["opens_today"] == 1
        finally:
            await helpers.stop_board(stop, task)


async def test_no_face_fails_closed(app_runner) -> None:
    async with app_runner(vision_mock="no_face") as (app, client):
        _harness, stop, task = await helpers.start_board(app)
        try:
            csrf = await login(client)
            await issue_pin(client, csrf)
            response = await unlock(client, "123456")
            assert response.status_code == 200
            assert response.json()["reason"] == "NO_FACE"
            # The board consumes the PIN on a successful verify, so the next
            # attempt is INVALID_PIN even though the box never opened.
            second = await unlock(client, "123456")
            assert second.json()["reason"] == "INVALID_PIN"

            stats = (await client.get("/api/v1/admin/stats")).json()["stats"]
            assert stats["opens_today"] == 0
            assert stats["no_face_7d"] == 1
            evidence = (await client.get("/api/v1/admin/evidence")).json()["evidence"]
            assert evidence[0]["outcome"] == "no_face"
        finally:
            await helpers.stop_board(stop, task)


async def test_vision_error_fails_closed(app_runner) -> None:
    async with app_runner(vision_mock="error") as (app, client):
        _harness, stop, task = await helpers.start_board(app)
        try:
            csrf = await login(client)
            await issue_pin(client, csrf)
            response = await unlock(client, "123456")
            assert response.status_code == 200
            assert response.json()["reason"] == "VISION_UNAVAILABLE"
            stats = (await client.get("/api/v1/admin/stats")).json()["stats"]
            assert stats["vision_error_7d"] == 1
            assert stats["opens_today"] == 0
        finally:
            await helpers.stop_board(stop, task)


async def test_face_override_skips_vision_but_not_pin(app_runner) -> None:
    async with app_runner(vision_mock="no_face") as (app, client):
        _harness, stop, task = await helpers.start_board(app)
        try:
            csrf = await login(client)
            await issue_pin(client, csrf)
            response = await client.post(
                "/api/v1/admin/face-override",
                json={"enabled": True, "minutes": 15},
                headers=helpers.csrf_headers(csrf),
            )
            assert response.status_code == 200
            assert response.json()["result"]["enabled"] is True

            assert (await unlock(client, "000000")).status_code == 200
            response = await unlock(client, "123456")
            assert response.status_code == 200
            assert response.json()["success"] is True

            status = (await client.get("/api/v1/admin/status")).json()
            assert status["face_override_until"] is not None
            events = (await client.get("/api/v1/admin/events")).json()["events"]
            assert any(event["type"] == "face_override_on" for event in events)
            assert any(event["type"] == "unlock_success" for event in events)
        finally:
            await helpers.stop_board(stop, task)


async def test_emergency_open_is_gated_rate_limited_and_audited(app_runner) -> None:
    async with app_runner(allow_emergency_open=True) as (app, client):
        _harness, stop, task = await helpers.start_board(app)
        try:
            csrf = await login(client)
            bad = await client.post(
                "/api/v1/admin/emergency-open",
                json={"confirm": "NO", "reason": "test"},
                headers=helpers.csrf_headers(csrf),
            )
            assert bad.status_code == 400
            assert bad.json()["reason"] == "CONFIRM_REQUIRED"

            response = await client.post(
                "/api/v1/admin/emergency-open",
                json={"confirm": "OPEN", "reason": "hardware failure"},
                headers=helpers.csrf_headers(csrf),
            )
            assert response.status_code == 200
            assert response.json()["success"] is True

            again = await client.post(
                "/api/v1/admin/emergency-open",
                json={"confirm": "OPEN", "reason": "second try"},
                headers=helpers.csrf_headers(csrf),
            )
            assert again.status_code == 429
            assert again.json()["reason"] == "RATE_LIMITED"

            stats = (await client.get("/api/v1/admin/stats")).json()["stats"]
            assert stats["emergency_total"] == 1
            events = (await client.get("/api/v1/admin/events")).json()["events"]
            assert any(event["type"] == "emergency_open" for event in events)
        finally:
            await helpers.stop_board(stop, task)


async def test_emergency_open_disabled_by_config(app_runner) -> None:
    async with app_runner(allow_emergency_open=False) as (app, client):
        _harness, stop, task = await helpers.start_board(app)
        try:
            csrf = await login(client)
            response = await client.post(
                "/api/v1/admin/emergency-open",
                json={"confirm": "OPEN", "reason": "test"},
                headers=helpers.csrf_headers(csrf),
            )
            assert response.status_code == 403
            assert response.json()["reason"] == "EMERGENCY_DISABLED"
        finally:
            await helpers.stop_board(stop, task)


async def test_box_offline_fails_closed(app_runner) -> None:
    async with app_runner() as (_app, client):
        await login(client)
        response = await unlock(client, "123456")
        assert response.status_code == 200
        assert response.json()["reason"] == "BOX_OFFLINE"


async def test_unlock_request_validation(app_runner, tmp_path: Path) -> None:
    async with app_runner() as (_app, client):
        await login(client)
        bad_pin = await unlock(client, "12")
        assert bad_pin.status_code == 400
        assert bad_pin.json()["reason"] == "BAD_REQUEST"

        bad_mime = await client.post(
            "/api/v1/unlock-request",
            data={"pin": "123456"},
            files={"image": ("frame.txt", b"hello", "text/plain")},
        )
        assert bad_mime.status_code == 400

    async with app_runner(max_image_bytes=10, database_path=tmp_path / "size.db") as (_app, client):
        await login(client)
        oversized = await client.post(
            "/api/v1/unlock-request",
            data={"pin": "123456"},
            files={"image": ("frame.jpg", b"x" * 20, "image/jpeg")},
        )
        assert oversized.status_code == 400
        assert oversized.json()["reason"] == "BAD_REQUEST"


async def test_bearer_token_admin_action(app_runner) -> None:
    async with app_runner() as (app, client):
        harness, stop, task = await helpers.start_board(app)
        try:
            response = await client.post(
                "/api/v1/admin/issue-pin",
                json={},
                headers={"Authorization": "Bearer test-admin-token"},
            )
            assert response.status_code == 200
            assert harness.issued == 1
        finally:
            await helpers.stop_board(stop, task)


async def test_evidence_path_traversal_is_rejected(app_runner) -> None:
    async with app_runner() as (app, client):
        await login(client)
        await app.state.db.add_evidence(
            "e_traversal",
            event_id=None,
            ts=int(time.time()),
            outcome="success",
            path="../escape.jpg",
            size=3,
            mime="image/jpeg",
        )
        response = await client.get("/api/v1/admin/evidence/e_traversal")
        assert response.status_code == 404
        response = await client.get("/api/v1/admin/evidence/e_missing")
        assert response.status_code == 404


async def test_stats_boundaries(app_runner) -> None:
    async with app_runner() as (app, client):
        await login(client)
        db = app.state.db
        settings = app.state.settings
        today = today_start(settings)
        week = week_start(settings)
        rows = [
            (today, "unlock_success"),
            (today - 1, "unlock_success"),
            (week, "emergency_open"),
            (week - 1, "unlock_success"),
        ]
        for ts, event_type in rows:
            await db.execute(
                "INSERT INTO events (ts, type, box_id, detail) VALUES (?, ?, ?, NULL)",
                (ts, event_type, settings.box_id),
            )
        stats = (await client.get("/api/v1/admin/stats")).json()["stats"]
        assert stats["opens_today"] >= 1
        assert stats["opens_week"] >= 2
        assert stats["emergency_total"] == 1
        assert len(stats["series"]) == 14
