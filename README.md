# Smart Parcel Box

Demo smart parcel box: a phone browser terminal, a cloud relay, and an ESP32 security core.

- **Design / source of truth:** [`smart_parcel_box_plan_v2.md`](smart_parcel_box_plan_v2.md)
- **Operator guide:** [`docs/runbook.md`](docs/runbook.md)
- **Demo script:** [`docs/demo-script.md`](docs/demo-script.md)
- **Rules for contributors and coding agents:** [`AGENTS.md`](AGENTS.md)

## Shape

- **ESP32** — generates/hashes/validates the rotating delivery PIN, enforces attempts/lockout/expiry/single-use, sends the PIN to Telegram, actuates the lock.
- **Relay (FastAPI)** — serves the HTTPS phone terminal, performs face-presence detection via a cloud vision API, carries photo alerts, and hosts the `/admin` dashboard.
- **Phone terminal** — HTTPS page with live camera preview and keypad; posts PIN + frame to the relay.
- **Admin dashboard** — stats, capture history, PIN rotate/revoke, lockout clear, 15-minute face-skip, and a gated/audited emergency open.
- **Transport** — HTTPS long-poll with acks; no MQTT.
- **Optional page host** — the ESP32 can serve the static terminal while the relay keeps `/api`, `/admin`, vision, and evidence. A named cloudflared tunnel path-routes one HTTPS origin; see `docs/cloudflared.example.yml` and the runbook.

## Quickstart

```bash
python -m venv .venv
. .venv/bin/activate
pip install -r backend/requirements.txt

cp backend/.env.example .env
# set ADMIN_TOKEN and DEVICE_TOKEN at minimum

# Optional: run without hardware
python scripts/fake_box.py --device-token "$DEVICE_TOKEN" --show-pin

uvicorn app.main:app --app-dir backend --reload --host 0.0.0.0 --port 8000
```

- Phone terminal: `http://localhost:8000/` (HTTPS via `cloudflared` for the camera)
- Admin: `http://localhost:8000/admin`
- Health: `http://localhost:8000/healthz`

For the ESP32, copy `firmware/include/secrets.h.example` to `firmware/include/secrets.h`, fill in Wi-Fi/relay/Telegram values, then:

```bash
# only needed after editing web/index.html, web/app.js, or web/style.css
python scripts/build_web_assets.py

pio run -d firmware
pio run -d firmware -t upload
pio device monitor -b 115200

# optional: production image on the ESP32-S3 N16R8
pio run -d firmware -e esp32s3
pio run -d firmware -e esp32s3 -t upload
```

Bench test image (separate env, not part of the production image) for the keypad, LCD, active buzzer, relay, Wi-Fi/SNTP, relay HTTPS auth, Telegram, PIN/NVS/lockout/expiry, live protocol, and static server. The testbench env targets an **ESP32-S3 N16R8** with native USB-JTAG (`/dev/ttyACM0`):

```bash
pio run -d firmware -e testbench
pio run -d firmware -e testbench -t upload
python -m serial.tools.miniterm --dtr 0 /dev/ttyACM0 115200
```

Wiring and the full menu are in [`docs/runbook.md`](docs/runbook.md#testbench-firmware-bench-only). The test image never prints a PIN.

To host the terminal on the ESP32, use a named cloudflared tunnel with the routing in `docs/cloudflared.example.yml`; `/api/*` and `/admin*` stay on the relay. Use the relay-hosted page if you only have a quick tunnel.

## Tests

```bash
pytest -q backend/tests
```

The suite covers command TTL/dedupe, ack idempotency, device auth, admin session/CSRF, the full unlock flow, lockout, no-face, vision error, face override, emergency gating/rate limiting, evidence auth/path traversal, and stats boundaries.

Status: **implementation follows plan §11**. Relay, fake box, web terminal, admin dashboard, tests, and firmware source are in place; hardware bench checks remain per the runbook.
