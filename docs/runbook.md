# Runbook — Smart Parcel Box (v2.1)

This is the operator's guide. The design is locked in `smart_parcel_box_plan_v2.md`; if the code and the plan disagree, the plan wins.

## 1. Prerequisites

- Python 3.11+ (tested on 3.14)
- PlatformIO Core (`pio`) for firmware
- `cloudflared` (or another HTTPS tunnel) for the phone camera
- A Telegram bot (BotFather) and the admin chat id
- Optional: Sightengine account for real face-presence checks
- ESP32 DevKit V1 (production) or ESP32-S3 N16R8 (current bench/testbench target), 5 V relay module, solenoid, 1N4007 flyback diode, separate 5 V supply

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

For the peripheral/subsystem bench image, see [Testbench firmware](#testbench-firmware-bench-only) below. It is a separate PlatformIO env and does not change the production image.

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

### Testbench firmware (bench only)

The production image has no keypad, LCD, or buzzer. `firmware/src/testbench_main.cpp` is a separate PlatformIO env used to verify each bench device and firmware subsystem in isolation. It is excluded from the production env by `build_src_filter`, so `pio run -d firmware` still builds only the production image.

```bash
pio run -d firmware -e testbench
pio run -d firmware -e testbench -t upload
python -m serial.tools.miniterm --dtr 0 /dev/ttyACM0 115200
```

It uses the same `firmware/include/secrets.h` as production for Wi-Fi, the relay URL/device token, and Telegram.

**Wiring (ESP32-S3 N16R8, current testbench target):**

| Device | Wiring |
|---|---|
| Relay / solenoid | GPIO47, active-low (`RELAY_ACTIVE_LOW=1`); production stays on GPIO18 |
| Active buzzer | GPIO21, HIGH = on (`TB_BUZZER_ACTIVE_HIGH=1`) |
| I2C LCD 16×2 | 0x27 backpack, SDA=GPIO9, SCL=GPIO10 |
| Keypad ribbon (9 wires) | DevKitC-1 **J1 pins 4–12**, in order: GPIO4, 5, 6, 7, 15, 16, 17, 18, 8 |
| Keypad columns 0–3 | GPIO4, GPIO5, GPIO6, GPIO7 (keypad pins 1–4) |
| Keypad rows 0–4 | logical rows: GPIO8, GPIO18, GPIO17, GPIO16, GPIO15 (ribbon pins 5–9 run bottom-to-top) |
| Status LED | GPIO2 (optional external LED) |

The testbench env now targets `board = esp32-s3-devkitc-1`, `board_build.arduino.memory_type = qio_opi`, and `upload_port = /dev/ttyACM0` (native USB-JTAG). The classic ESP32 DevKit V1 map is kept here for reference: relay 18, buzzer 19, LCD SDA21/SCL22, keypad rows 13/14/25/26/27, columns 32/33/4/23, LED 2. Re-map in `firmware/include/testbench_pins.h` if you move back to that board.

The keypad is the same 5×4 membrane keypad as the lab9 project. Its header pins 1–4 are columns and 5–9 are rows; the key map is unchanged. The 9-wire ribbon is tied as one group, so it plugs into the single consecutive **J1 4–12** run (GPIO4/5/6/7/15/16/17/18/8) instead of fanning out. On this keypad the row wires run bottom-to-top (ribbon pin 5 is the bottom row, pin 9 is the top), so the firmware's logical row order is reversed: **GPIO8 (top), GPIO18, GPIO17, GPIO16, GPIO15 (bottom)**. Those GPIO numbers avoid the S3 native USB pins (19/20), the strapping/JTAG pins (0/3/45/46), and the flash/PSRAM pins (26–37). If keys come out scrambled, adjust the row/column order in `firmware/include/testbench_pins.h`. If the LCD backpack is at `0x3F`, change `TB_LCD_I2C_ADDR` there too.

**Serial console (S3):** the app uses the native USB-JTAG CDC (`HWCDC`), selected with `-DARDUINO_USB_CDC_ON_BOOT=1` and the board's default `ARDUINO_USB_MODE=1`. Open `/dev/ttyACM0` at 115200 with **DTR deasserted**; if `pio device monitor` is silent, use a pyserial/miniterm session that does not assert DTR. The ROM log shows `boot:0x8 (SPI_FAST_FLASH_BOOT)` when the app starts; `boot:0x3 (DOWNLOAD)` means BOOT is still low and the app did not start.

**Menu** (type the key on the keypad or over serial):

| Key | Test |
|---|---|
| `1` | LCD/I2C scan (0x20–0x27, 0x38–0x3F), backlight toggle |
| `2` | Keypad monitor; every key is printed, `S` exits |
| `K` (serial) | Raw keypad matrix: prints the scanned row/col; serial `S` exits |
| `3` | Active buzzer: short, long, triple beep |
| `4` | Relay: safe-boot check, 1 s / 2 s pulses, clamp math (200→1000 ms, 9000→8000 ms), ends inactive |
| `5` | Wi-Fi connect + SNTP |
| `6` | Relay HTTPS: `/healthz` and a device endpoint without a token (expect 401); no pending command is consumed |
| `7` | Telegram text message (no PIN) |
| `8` | PIN lifecycle: wrong, correct, single-use, revoke, NVS key lengths, PBKDF2 timing |
| `9` | Lockout: three wrong attempts, correct-while-locked, `clearLockout`, single-use |
| `0` | Expiry: needs SNTP; issue a 1-minute PIN, wait 65 s, expect rejected + expired; `S` cancels |
| `*` | Live production `Protocol`: long-poll, dispatch, actuate, ack. The relay may energise the solenoid. Trigger `/newpin` to test board-generated PIN → Telegram, then verify it with `N` |
| `#` | Static web server: starts :80 and self-fetches `/`, `/app.js`, `/style.css` |
| `N` | Enter a PIN from Telegram (masked); prints only `pin_ok/locked_out/attempts_left` |
| `U` | PIN status flags + NVS probe |
| `S` | Back to menu / stop |
| `L` / `R` | Previous / next LCD page |

**Rules:**

- The test image keeps invariant #2: it never prints or displays a PIN. To test a correct PIN manually, read the PIN from the Telegram message and type it under `N`. Menu `8`/`9`/`0` hold the plaintext in RAM only, report verdicts, and revoke it; those self-test PINs are never sent to Telegram. Use live mode `*` + `/newpin` to test the production PIN → Telegram path.
- Menu `8`, `9`, and `0` rewrite the `smartbox` NVS namespace. Run `/newpin` after bench tests before a demo.
- Menu `4` and `*` energise the relay. Keep the solenoid on its own 5 V feed with the 1N4007 flyback diode; disconnect the solenoid for the polarity check.
- `*` blocks for up to `POLL_WAIT_S` while long-polling; `S` takes effect after the current poll returns. Leaving live mode forces the relay inactive and resets the protocol state.
- **Power-cycle persistence check:** issue a PIN via `/newpin`, press `U`, power-cycle, press `U` again; the PIN state must be the same. Then use `N` to verify the Telegram PIN.
- The keypad, buzzer, and LCD are bench instruments only. Do not add them to `firmware/src/main.cpp`.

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
