# AGENTS.md

Instructions for AI coding agents working in this repository. Read this before touching code.

## Read first

1. `smart_parcel_box_plan_v2.md` — the locked design (v2.1, board-authoritative) and the only source of truth for behavior.
2. `docs/runbook.md` and `docs/demo-script.md` — once they exist, they define how the system is run and accepted.

If the plan and the code disagree, the plan wins; fix the code or update the plan with the human.

## Project snapshot

A demo **smart parcel box**. The **ESP32 is the security core**: it generates and hashes the rotating delivery PIN, stores it in NVS, validates it locally, enforces attempts/lockout/expiry/single-use, sends the PIN to the owner over Telegram, and actuates the lock. A cloud **relay** serves the HTTPS API, performs face-*presence* detection via a cloud vision API, stores evidence, carries owner photo alerts, and hosts the admin dashboard. The ESP32 can optionally serve the static phone terminal behind a TLS-terminating named tunnel (plan D10); the relay keeps `/api`, `/admin`, vision, and evidence. Phone ↔ board messaging is HTTPS long-poll with acks. No MQTT. An **admin dashboard** at `/admin` adds stats, capture history, and gated recovery controls (plan §16).

Status: **implementation in place**; hardware bench checks and real provider credentials remain per the runbook.

## Non-negotiable invariants (MUST)

1. **The board owns the PIN.** Generation, hashing, storage, validation, attempts, lockout, expiry, and single-use live on the ESP32. The relay must never generate, store, or return a PIN.
2. **The PIN leaves the board exactly once**, in the Telegram message to the admin chat. Never log it, never put it in an ack, never send it to the relay, never write it to SQLite.
3. **The relay sees the PIN only in transit** (`verify_pin`) and must not persist or log it.
4. **Fail closed.** Vision errors, timeouts, and unknown states must never unlock. `VISION_UNAVAILABLE` ≠ `NO_FACE`.
5. **Clamp unlock duration** to `[1000, 8000]` ms on the **relay and** the board. The board also enforces a hard cutoff.
6. **Firmware is non-blocking.** No `delay()` > 50 ms in the main path, no unbounded `while` loops. Use a `millis()` state machine.
7. **Relay is safe at boot** (inactive level first) and honors `RELAY_ACTIVE_LOW`.
8. **Every actuator command has a unique id.** Relay enforces TTL; board dedupes (ring buffer).
9. **Auth:** device endpoints require `X-Device-Token`; admin requires the Telegram admin chat id or `ADMIN_TOKEN`. No public admin route.
10. **Photos and vision stay on the relay.** The board sends text only. The board may serve the static terminal page (D10) but must never accept, forward, or store image bytes. Do not add image handling to the firmware.
11. **No MQTT.** Removed deliberately (D3).
12. **Secrets live only in `.env` / `include/secrets.h`** (both gitignored). Commit the `.example` files only.
13. **Break-glass is gated and audited.** `emergency_unlock` (bypasses PIN + camera) is off unless `ALLOW_EMERGENCY_OPEN=true`, requires an admin session + typed confirmation + reason, is rate-limited, logged, and alerted to Telegram. Normal `unlock` is only reachable through the relay's verified flow.
14. **Evidence is admin-only and short-lived.** Captures are served only through the authenticated `/api/v1/admin/evidence/{id}` route (never static), pruned by `EVIDENCE_RETENTION_DAYS`. No PIN material is ever stored with an image.

## Repo layout (target)

```
backend/app/   FastAPI relay: main, config, api, admin, auth, evidence, service, timeutil, db, commands, vision, telegram
backend/tests/ pytest
firmware/      PlatformIO: main + pin_store + protocol + telegram_client + static web_server + CA headers
               testbench_main.cpp + include/testbench_pins.h = bench-only device test image (ESP32-S3 N16R8, USB-JTAG)
web/           vanilla HTML/CSS/JS: courier terminal + admin dashboard, same-origin
scripts/       fake_box.py, build_web_assets.py, issue_pin.sh, revoke_pin.sh
docs/          runbook.md, demo-script.md, cloudflared.example.yml
```

## Commands

```bash
# Relay (from repo root)
python -m venv .venv && . .venv/bin/activate
pip install -r backend/requirements.txt
uvicorn app.main:app --app-dir backend --reload --host 0.0.0.0 --port 8000
# Admin dashboard: http://localhost:8000/admin (ADMIN_TOKEN)
# Health: http://localhost:8000/healthz

# Tests
pytest -q backend/tests

# Public HTTPS for the phone and device (dev)
cloudflared tunnel --url http://localhost:8000

# Firmware
python scripts/build_web_assets.py   # after editing web terminal assets
pio run -d firmware
pio run -d firmware -t upload
pio device monitor -b 115200

# Production image on the ESP32-S3 N16R8 (optional; default env is the DevKit V1)
pio run -d firmware -e esp32s3
pio run -d firmware -e esp32s3 -t upload

# Bench test image (ESP32-S3: keypad + LCD + buzzer + relay + network + PIN/NVS)
# [env:testbench] sets upload_port = /dev/ttyACM0 (native USB-JTAG).
pio run -d firmware -e testbench
pio run -d firmware -e testbench -t upload
python -m serial.tools.miniterm --dtr 0 /dev/ttyACM0 115200

# Simulate the board without hardware
python scripts/fake_box.py --box-id box01 --base-url http://localhost:8000
```

## Conventions

- **Python (relay):** 3.11+, type hints, pydantic v2, `ruff` + `black`. Async I/O only (`httpx.AsyncClient`, `aiosqlite`). No `requests` in async handlers. Unix seconds UTC. IDs `c_`/`r_` + uuid4 hex. **No PIN hashing or PIN storage in Python.**
- **C++ (firmware):** PlatformIO + Arduino framework. Pin **ArduinoJson v6**. Explicit state enum, small functions, no dynamic allocation in the hot loop, no blocking delays. Use `mbedtls` for PBKDF2 and a hand-written constant-time compare.
- **Web:** vanilla JS, no build step, no framework, same-origin only.
- **API errors:** HTTP 200 with `{ "success": false, "reason": "<STABLE_CODE>" }` for domain failures; 429 only for lockout; 4xx for malformed requests.
- **Logging:** structured, no PINs, no tokens, no Telegram URLs (they contain the bot token), no image bytes.

## Domain glossary

- **Delivery** — one parcel handover; the board holds exactly one active rotating PIN for it.
- **Rotating PIN** — 6-digit, board-generated, PBKDF2-hashed in NVS, single-use, expiring.
- **Presence detection** — "is there a human face?", not identity. No enrollment, no liveness.
- **Issue** — board generates a PIN, stores the hash, sends the plaintext to Telegram, revokes the previous PIN.
- **Verify** — relay forwards a candidate PIN; the board returns `{pin_ok, locked_out, attempts_left}`.
- **Command** — relay→board `{id, type, payload}` with a TTL.
- **Ack** — board→relay `{command_id, status, result}`; the phone's success is gated on the unlock ack.
- **Long-poll** — board `GET /commands?wait=20` returning when a command is queued or on timeout.
- **Lockout** — board-enforced cooldown after `MAX_ATTEMPTS`; reported to the relay, which sends the photo alert.
- **Face override** — time-boxed admin window (default 15 min) that skips the vision check; the PIN is still required.
- **Emergency open** — break-glass admin action that bypasses PIN + camera for one actuation; config-gated, audited, alerted.
- **Evidence** — a captured request image stored on the relay, admin-only, pruned by retention.

## Security checklist for every change

- [ ] No PIN material in the relay, SQLite, logs, errors, or acks.
- [ ] No PIN printed on the serial console (including `verify_pin` payloads).
- [ ] Device/admin endpoints still authenticated.
- [ ] Admin POSTs are CSRF-protected; destructive actions are audited and alerted.
- [ ] Evidence requires the admin session and is never under a static path.
- [ ] Emergency/face-override paths are config-gated and fail safe when the box is offline.
- [ ] Duration still clamped on both sides.
- [ ] Vision failure paths still fail closed.
- [ ] New outbound HTTP has a timeout.
- [ ] The ESP32 static host serves only whitelisted GET assets; no admin, image, or write endpoints.
- [ ] No secret added to git.

## Testing & definition of done

- Unit tests for: command TTL/dedupe, ack idempotency, relay timeouts, vision mock branches, Telegram admin allowlist.
- Board-semantics tests via `scripts/fake_box.py` (it must implement generate/hash/verify/attempts/lockout/expiry the same way the firmware does).
- E2E without hardware: fake box + `VISION_MOCK` covering the plan's §8 failure matrix.
- `firmware/src/web_assets.h` must match `web/index.html`/`app.js`/`style.css`; run `python scripts/build_web_assets.py` after editing them (the test suite enforces this).
- Firmware compiles clean; bench steps in the runbook (relay polarity, solenoid, safe boot, PBKDF2 timing, static page + camera via tunnel) executed at least once.
- The bench test image (`-e testbench`, ESP32-S3 N16R8 over `/dev/ttyACM0`) is used for the peripheral checks: keypad, LCD, buzzer, relay, Wi-Fi/SNTP, relay HTTPS auth, Telegram, PIN/NVS/lockout/expiry, live protocol, and the static server. It is bench-only, never part of the production image, and **must never print a PIN** (manual entry is masked).
- The demo script (plan §12) passes end to end, including offline, replay, power-cycle persistence, and expiry.
- Docs updated if behavior changed.

## Hardware gotchas

- **Relay polarity:** many 5 V modules are active-low. Bench-verify before trusting `RELAY_ACTIVE_LOW`; otherwise the box boots unlocked.
- **Power:** give the solenoid its own 5 V feed (or a large bulk cap). Wi-Fi TX + solenoid inrush on one rail causes brownouts.
- **Flyback diode:** 1N4007 or better across the solenoid, cathode to `+`, anode to `−`.
- **Fail-secure:** power loss = locked. A cut during the unlock window re-locks early; intended.
- **No camera on the board:** the production DevKit V1 has no PSRAM; the S3 bench board has PSRAM but the firmware must not use it for images. Do not add image handling to the firmware.
- **ESP32 static host:** read-only GET assets from PROGMEM; the camera page must be reached through an HTTPS tunnel, not the board's LAN IP.
- **Bench test wiring (ESP32-S3 N16R8):** the 5×4 keypad ribbon uses the consecutive J1 pins 4–12 = GPIO4/5/6/7/15/16/17/18/8 (keypad pins 1–4 are columns, 5–9 are rows). The keypad row wires run bottom-to-top, so the firmware's logical rows are GPIO8/GPIO18/GPIO17/GPIO16/GPIO15. Bench relay GPIO47 (active-low; production stays on GPIO18), active buzzer GPIO21 (active-high), LCD I2C 0x27 on SDA9/SCL10, optional status LED GPIO2. Avoid USB 19/20, strapping 0/3/45/46, and flash/PSRAM 26–37. The key map matches the lab9 project. The old DevKit V1 map was relay 18, buzzer 19, LCD 21/22, rows 13/14/25/26/27, columns 32/33/4/23, LED 2. See `firmware/include/testbench_pins.h` and the runbook.

## Ask before

- Moving PIN authority back to the relay, or storing a PIN anywhere except board NVS.
- Adding images, vision, or Telegram photo uploads to the firmware.
- Adding dynamic, admin, or image endpoints to the ESP32 web server; it is a static asset host only.
- Reintroducing MQTT, replacing long-poll, or splitting into multiple services.
- Widening the duration clamp or relaxing any invariant above.
- Adding dependencies that need accounts, billing, or a second cloud.
- Adding multi-box tenancy, user accounts, or OAuth.
- Making `emergency_unlock` default-on, weakening its confirmation/audit, or displaying a PIN in the admin UI.
- Serving evidence from a public/static route or extending retention without a privacy note.
- Committing anything under `.env`/`secrets.h` or any binary evidence.

## Working agreement

Keep changes small and reviewable. If a decision in the plan changes, update `smart_parcel_box_plan_v2.md` in the same change and call it out. Do not invent requirements; prefer the smallest thing that satisfies the demo.
