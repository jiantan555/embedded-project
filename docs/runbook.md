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

`DEV_INSECURE_TLS=1` in the example is for local development only. For a real deployment set it to `0`, use the bundled `firmware/src/telegram_root_ca.h`, and add the relay/Cloudflare CA to `firmware/src/tls_roots.h`.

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

### 3.1 Default: the relay hosts the terminal page

```bash
cloudflared tunnel --url http://localhost:8000
```

Put the tunnel URL (no trailing slash) in `firmware/include/secrets.h` as `API_BASE`, and open the phone page at the tunnel URL. This is the simplest mode and works with a quick tunnel.

### 3.2 Optional: the ESP32 hosts the terminal page

The board can serve the static phone terminal while the relay keeps the API, vision, evidence, and admin dashboard. The phone still posts `pin + image` to the relay; the board never sees image bytes.

**Requirements:** a **named** Cloudflare Tunnel (quick tunnels cannot path-route) and a DHCP reservation for the ESP32.

1. Generate the firmware asset header after editing the terminal page:

   ```bash
   python scripts/build_web_assets.py
   ```

   `firmware/src/web_assets.h` is generated from `web/index.html`, `web/app.js`, and `web/style.css`. The test suite fails if it is stale.

2. Build/flash the firmware. The board starts a read-only static server on port 80 when Wi-Fi connects. It serves only `/`, `/index.html`, `/app.js`, `/style.css`, and `/favicon.ico`.

3. Create the named tunnel and DNS route:

   ```bash
   cloudflared tunnel create smartbox
   cloudflared tunnel route dns smartbox box.example.com
   ```

4. Copy and edit the routing example:

   ```bash
   cp docs/cloudflared.example.yml ~/.cloudflared/config.yml
   # set credentials-file, hostname, and the ESP32's LAN IP
   cloudflared tunnel run smartbox
   ```

   The ingress rules send `/api/*`, `/admin*`, and `/healthz` to the relay, and everything else to the ESP32.

5. Set the board and relay to the same public origin:

   ```dotenv
   # firmware/include/secrets.h
   API_BASE "https://box.example.com"

   # .env (relay)
   COOKIE_SECURE=true
   ```

6. Open `https://box.example.com/` on the phone and `https://box.example.com/admin` for the dashboard.

Notes:

- The phone **must** use the tunnel URL. Opening `http://192.168.x.x` on the board gives no camera access because it is not a secure context; the page will tell you.
- The board's static server has no admin, image, or write endpoints. The relay still stores evidence and performs vision.
- If the tunnel connector host is off, the page and the relay API are both unavailable. The board itself keeps running and polling whatever `API_BASE` points at.
- If you only have a quick tunnel, use the relay-hosted page in §3.1. The ESP32 page can still be used on the LAN for layout testing, but the camera will be blocked.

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

If you changed the terminal page, regenerate the firmware asset header first:

```bash
python scripts/build_web_assets.py
```

Then build and flash:

```bash
pio run -d firmware
pio run -d firmware -t upload
pio device monitor -b 115200
```

Expected boot sequence:

1. Relay is driven inactive before Wi-Fi starts.
2. Wi-Fi connects; SNTP syncs (or logs that it is unsynced).
3. Static terminal server starts on port 80 (`[web] static terminal on :80`).
4. First long-poll starts.
5. `/newpin` causes the board to send the PIN to Telegram.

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
| ESP32 page loads but camera is blocked | You are on `http://192.168.x.x`; open the HTTPS tunnel URL instead. |
| ESP32 page gets 404 on `/api/...` | Named-tunnel ingress missing the `^/api/.*` rule, or a quick tunnel is in use. |
| `/admin.js` or `/admin.css` 404 | Add the `^/admin.*` rule before the ESP32 catch-all. |
| ESP32 page not reachable | Board Wi-Fi, port 80, DHCP reservation, or the tunnel connector host is down. |
| Firmware asset header stale | Run `python scripts/build_web_assets.py` and reflash. |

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
- The ESP32 static host is GET-only, whitelisted, read-only, and has no admin/image endpoints.
- `DEV_INSECURE_TLS=0` with pinned CAs before leaving the demo bench.
