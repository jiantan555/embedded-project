# Demo script — Smart Parcel Box

Goal: demonstrate board-authoritative PIN handling, fail-closed vision, lockout, recovery controls, and the admin dashboard in about 10–12 minutes.

## Preflight (5 minutes before)

- [ ] Relay running: `uvicorn app.main:app --app-dir backend --host 0.0.0.0 --port 8000`
- [ ] Tunnel up: `cloudflared tunnel --url http://localhost:8000`
- [ ] Board (or `scripts/fake_box.py`) polling; `/healthz` shows `box_online: true`
- [ ] `.env` has `BOX_ID`, `ADMIN_TOKEN`, `DEVICE_TOKEN`, Telegram token/chat id
- [ ] `VISION_MOCK=face` for the happy path
- [ ] Phone on the tunnel URL, camera permission granted
- [ ] Admin dashboard open at `/admin`, signed in
- [ ] Telegram admin chat visible on a second device/screen
- [ ] Relay inactive at boot; solenoid powered from its own 5 V feed

## 1. Safe boot

1. Power-cycle the board.
2. Show serial: relay inactive, Wi-Fi, SNTP, first poll.
3. Say: "The board is the security core; the relay stores no PIN."

Expected: no relay click at boot; board appears online in the dashboard.

## 2. Issue a PIN

1. Send `/newpin` to the bot (or run `./scripts/issue_pin.sh`).
2. Show the Telegram message from the board with the 6-digit PIN and expiry.
3. Point out: the relay does not display or return the PIN; the page says "New PIN sent by the board to Telegram."

Expected: dashboard event `pin_issued`; no PIN anywhere in the relay UI/DB.

## 3. Happy path

1. Enter the PIN on the phone.
2. Keep your face in frame; tap OK.
3. Wait for "Unlocked" (only after the board's unlock ack).
4. Show the Telegram photo alert.
5. Show the dashboard: opens today/week +1, chart bar, capture with `success` badge, `unlock_success` event.

Expected: one actuation, duration clamped, phone success gated on the ack.

## 4. Wrong PIN and lockout

1. Enter a wrong PIN three times.
2. Third attempt returns `LOCKED_OUT` (HTTP 429); show the phone message.
3. Try the correct PIN during the cooldown: still rejected.
4. Show one Telegram security alert with a photo.
5. In the dashboard, click **Clear lockout**.
6. Enter the correct PIN again: unlocked.

Expected: board increments attempts, triggers lockout, and reports it; relay alerts once. The relay does not decide lockout.

## 5. No face

1. Issue a fresh PIN.
2. Cover the camera (or use `VISION_MOCK=no_face`).
3. Enter the correct PIN.
4. Phone shows `NO_FACE`; box stays locked; owner gets a photo alert.

Expected: fail closed. Note that a vision *error* is a different reason.

## 6. Vision error

1. Set `VISION_MOCK=error` in `.env`, restart the relay.
2. Issue a fresh PIN.
3. Attempt with the correct PIN.
4. Phone shows `VISION_UNAVAILABLE`; box stays locked; owner gets a distinct text alert.

Expected: `VISION_UNAVAILABLE` ≠ `NO_FACE`; both fail closed.

## 7. Face override (camera/API down)

1. Set `VISION_MOCK=no_face` (or leave the camera covered).
2. In the dashboard, click **Skip face check · 15 min**.
3. Issue a fresh PIN.
4. Enter the correct PIN: unlocked even with no face.
5. Point out: the PIN was still required; the override expires in 15 minutes and is logged/alerted.

Expected: `face_override_on` event; PIN not bypassed.

## 8. Emergency open (break glass)

1. Click **Emergency open**.
2. Try a wrong confirmation: the request is rejected.
3. Type `OPEN` and a reason (e.g. "camera broken during demo"); submit.
4. Box actuates; Telegram gets an `EMERGENCY OPEN` alert; dashboard event `emergency_open`.
5. Try again immediately: rate-limited.

Expected: config-gated (`ALLOW_EMERGENCY_OPEN=true`), typed confirmation, reason, rate limit, audit, alert. If the box is offline, the control is disabled and the runbook says use the physical key.

## 9. Revoke

1. Send `/revoke` (or click **Revoke PIN**).
2. Enter the old PIN: `INVALID_PIN`.
3. Issue a fresh PIN and unlock.

Expected: immediate revocation on the board.

## 10. Power-cycle persistence

1. Issue a PIN; optionally trigger a lockout.
2. Power-cycle the board.
3. The PIN, attempts, lockout, and expiry survive in NVS.
4. A used PIN stays used.

Expected: no reset on reboot.

## 11. Box offline

1. Stop the board/fake box.
2. Attempt an unlock: `BOX_OFFLINE`.
3. Issue a command from the dashboard: it fails; the page shows "Box offline — use the physical key."
4. Confirm no late actuation after the command TTL.

Expected: fail closed; no queued unlock after TTL.

## 12. Replay / dedupe

1. Use the test suite: `pytest -q backend/tests` (command TTL/dedupe and ack idempotency).
2. Optional live check: the fake box's dedupe ring acks a repeated command id without re-actuating.

Expected: exactly one actuation per command id.

## 13. Expiry

1. Issue a PIN with a 1-minute TTL: `/newpin 1` (or `./scripts/issue_pin.sh 1`).
2. Wait for expiry.
3. Enter the correct PIN: rejected.
4. Issue a fresh PIN: works.

Expected: expiry enforced on the board (when SNTP is synced); single-use still applies unsynced.

## 14. Dashboard review

Show:

- Opens today / this week, failed attempts (7 d), no-face rejections, emergency opens, last unlock.
- 14-day chart.
- Captures gallery with outcomes (`success`, `no_face`, `vision_error`, `locked_out`).
- Events table: `pin_issued`, `pin_invalid`, `pin_locked_out`, `face_override_on`, `emergency_open`, `unlock_success`, etc.
- Evidence is admin-only and pruned; the relay stores no PIN material.

## Acceptance checklist

- [ ] Board generates/hashes/stores/validates the PIN; relay never stores or returns it.
- [ ] PIN leaves the board only in the Telegram message.
- [ ] Wrong PIN attempts and lockout are enforced on the board.
- [ ] Vision errors and no-face both fail closed with distinct reasons/alerts.
- [ ] Unlock success is shown only after the board ack.
- [ ] Duration clamped on relay and board.
- [ ] Power-cycle persistence works.
- [ ] Revoke invalidates immediately.
- [ ] Offline and expired commands do not unlock.
- [ ] Emergency open is gated, confirmed, rate-limited, logged, and alerted.
- [ ] Evidence is admin-only, authenticated, and pruned.
- [ ] No secrets or PINs in logs, SQLite, acks, or the admin UI.
