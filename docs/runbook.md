# Runbook — Smart Parcel Box (v2.1)

This is the operator's guide. The design is locked in `smart_parcel_box_plan_v2.md`; if the code and the plan disagree, the plan wins.

## 1. Prerequisites

- Python 3.11+ (tested on 3.14)
- PlatformIO Core (`pio`) for firmware
- `cloudflared` (or another HTTPS tunnel) for the phone camera
- A Telegram bot (BotFather) and the admin chat id
- Optional: Sightengine account for real face-presence checks
- ESP32 DevKit V1, 5 V relay module, solenoid, 1N4007 flyback diode, separate 5 V supply

## 2. Secrets and configuration

Secrets live only in `.env` (relay) and `firmware/include/secrets.h` (board). Both are gitignored.

```bash
cp backend/.env.example .env
# edit .env
```

Minimum values:

```dotenv
BOX_ID=box01
ADMIN_TOKEN=<random, long>
DEVICE_TOKEN=<random, long, same value in secrets.h>
```

Generate them:

```bash
python -c 'import secrets; print(secrets.token_hex(24))'
```

Load `.env` into a shell when needed:

```bash
set -a; . ./.env; set +a
```

Firmware:

```bash
cp firmware/include/secrets.h.example firmware/include/secrets.h
# edit WIFI_SSID, WIFI_PASS, API_BASE, BOX_ID, DEVICE_TOKEN,
#      TELEGRAM_BOT_TOKEN, TELEGRAM_ADMIN_CHAT_ID
```

`DEV_INSECURE_TLS=1` in the example is for local development only. For a real deployment set it to `0` and provide `RELAY_ROOT_CA` (and `TELEGRAM_ROOT_CA`) in `secrets.h`.

## 3. Run the relay

```bash
python -m venv .venv
. .venv/bin/activate
pip install -r backend/requirements.txt
uvicorn app.main:app --app-dir backend --reload --host 0.0.0.0 --port 8000
```

Run exactly **one** uvicorn worker: the command queue and ack Futures are in memory.

Health check:

```bash
curl http://localhost:8000/healthz
```

Public HTTPS for the phone and board:

```bash
cloudflared tunnel --url http://localhost:8000
```

Put the tunnel URL (no trailing slash) in `firmware/include/secrets.h` as `API_BASE`, and open the phone page at the tunnel URL.

## 4. Simulate the board (no hardware)

```bash
set -a; . ./.env; set +a
python scripts/fake_box.py --device-token "$DEVICE_TOKEN" --show-pin
```

- The fake box implements PIN generation, PBKDF2, NVS-like JSON state, single-use, expiry, attempts/lockout, dedupe, duration clamping, and acks.
- State: `data/fake_box_box01.json` (gitignored).
- Dev PIN file: `data/fake_box_box01_pin.txt` (mode 0600).
- `--show-pin` prints the PIN to stdout for local testing; never use it on a shared terminal.
- `--reset` clears state. `--iterations N` stops after N polls (tests).
- The board sends the PIN to Telegram when `TELEGRAM_BOT_TOKEN` and `TELEGRAM_ADMIN_CHAT_ID` are set; otherwise use the dev PIN file.

Issue a PIN:

```bash
set -a; . ./.env; set +a
./scripts/issue_pin.sh
# or with a TTL:
./scripts/issue_pin.sh 60
```

Revoke:

```bash
./scripts/revoke_pin.sh
```

The relay never returns the PIN. The board sends it to Telegram.

## 5. Flash the real board

```bash
pio run -d firmware
pio run -d firmware -t upload
pio device monitor -b 115200
```

Expected boot sequence:

1. Relay is driven inactive before Wi-Fi starts.
2. Wi-Fi connects; SNTP syncs (or logs that it is unsynced).
3. First long-poll starts.
4. `/newpin` causes the board to send the PIN to Telegram.

### Bench checks (do once)

- **Relay polarity:** with the solenoid disconnected, confirm the module is de-energised at boot. If it clicks at boot, flip `RELAY_ACTIVE_LOW`.
- **Safe boot:** power-cycle 5 times; the lock must stay closed every time.
- **Solenoid:** separate 5 V feed, common ground, 1N4007 across the coil (cathode to +, anode to −), bulk capacitor if needed. Confirm no brownout on Wi-Fi TX + actuation.
- **PBKDF2 timing:** build with `-DBENCHMARK_PBKDF2=1` and read `[crypto] PBKDF2 ... ms` on serial. Target < ~300 ms. Tune `PBKDF2_ITERATIONS` down if needed; the 10⁶ PIN space is the real ceiling.
- **Power loss:** cut power during the unlock window; the lock must re-lock immediately.

## 6. Telegram bot

1. Create a bot with BotFather; copy the token into `.env` and `secrets.h`.
2. Send a message to the bot, then read the chat id from `getUpdates` (the relay poller also consumes updates, so do this before starting the relay).
3. Put the chat id in `.env` and `secrets.h`.

Only the relay polls `getUpdates`; the board only sends messages. Commands:

- `/newpin [ttl_min]`
- `/revoke`
- `/clear_lockout`
- `/status`
- `/help`

## 7. Vision

Real provider:

```dotenv
VISION_MOCK=off
SIGHTENGINE_USER=...
SIGHTENGINE_SECRET=...
```

Local demo:

```dotenv
VISION_MOCK=face        # always a face
# VISION_MOCK=no_face   # fail closed, NO_FACE
# VISION_MOCK=error     # fail closed, VISION_UNAVAILABLE
```

Vision errors are **not** "no face": both keep the box locked, but the reason and alert differ. Never log image bytes.

## 8. Admin dashboard

Open `https://<tunnel>/admin` and sign in with `ADMIN_TOKEN`.

- The token is exchanged for a signed, HttpOnly, SameSite=Strict session cookie. It is never put in `localStorage` or the URL.
- POSTs require a CSRF header supplied by the page.
- Set `COOKIE_SECURE=true` when serving over HTTPS (tunnel or production).
- Stats: opens today/this week, failed attempts (7 d), no-face (7 d), emergency opens, last unlock, 14-day chart.
- Captures: authenticated evidence gallery, outcome badge, click to enlarge.
- Events: audit table (IP, reasons, command ids; no PINs).
- Controls:
  - **Issue new PIN** — the board generates it and sends it to Telegram. The page never displays it.
  - **Revoke PIN**.
  - **Clear lockout**.
  - **Skip face check (15 min)** — PIN still required; useful when the vision API or camera is down.
  - **Emergency open** — bypasses PIN + camera for one actuation. Requires `ALLOW_EMERGENCY_OPEN=true`, typed `OPEN`, a reason, and is rate-limited (default 1 / 5 min, 3 / h), logged, and alerted.
- If the box is offline, no software control can actuate it. Use the physical key.

Evidence defaults: `EVIDENCE_MODE=success_and_security`, `EVIDENCE_RETENTION_DAYS=7`, `EVIDENCE_MAX_MB=500`. Images are served only through `/api/v1/admin/evidence/{id}`, never as static files.

## 9. Tests

```bash
.venv/bin/pytest -q backend/tests
```

The suite covers command TTL/dedupe, ack idempotency, device auth, admin session/CSRF, the full unlock flow, lockout, no-face, vision error, face override, emergency gating/rate limiting, evidence auth/path traversal, and stats boundaries.

Firmware compiles clean with PlatformIO; bench steps above are manual.

## 10. Troubleshooting

| Symptom | Check |
|---|---|
| Board polls 401 | `DEVICE_TOKEN` in `secrets.h` must match `.env`. |
| Phone camera won't start | Page must be HTTPS; allow camera permission; try another browser. |
| `BOX_OFFLINE` | Board not polling, wrong `API_BASE`, TLS failure, or Wi-Fi down. Check serial and `/healthz`. |
| Telegram has no PIN | Board could not reach Telegram; check token/chat id and TLS. The relay cannot send the PIN. |
| `VISION_UNAVAILABLE` | Provider credentials/timeout. Fix the provider or use a 15-min face override (PIN still required). |
| `NO_FACE` | Camera framing/lighting; not the same as a vision error. |
| Admin login 429 | Login rate limit; wait 5 minutes. |
| Emergency button disabled | `ALLOW_EMERGENCY_OPEN=false` or the box is offline. |
| Captures empty | `EVIDENCE_MODE=off` or the outcome is not in `success_and_security`. |
| Cookie not sent over HTTPS | Set `COOKIE_SECURE=true` only when HTTPS is actually used. |
| Board locks out during a demo | Wait `LOCKOUT_MIN`, or clear it from the dashboard/Telegram. |

## 11. Security checklist

- No PIN in relay logs, SQLite, acks, errors, or the admin UI.
- No PIN printed on serial. The fake box prints only with `--show-pin`.
- Device token and admin token are strong and gitignored.
- Admin POSTs are CSRF-protected; destructive actions are audited and alerted.
- Evidence is admin-only and pruned.
- Emergency open is config-gated and audited.
- Duration is clamped on both sides.
- Vision failures fail closed.
- Outbound HTTP has timeouts.
- `DEV_INSECURE_TLS=0` with pinned CAs before leaving the demo bench.
