# Smart Parcel Box — Implementation Plan v2.1

**Status:** locked for implementation (board-authoritative revision)
**Supersedes:** `smart_parcel_box_implementation_plan.md` (v1), plan v2
**Audience:** implementation agents and the human operator

---

## 0. Locked decisions

| ID | Decision | Choice |
|----|----------|--------|
| D1 | What "AI detects a face" means | **Presence** — any human face + valid PIN unlocks. No identity, no enrollment, no liveness. |
| D2 | Where detection runs | **Cloud API** (Sightengine, behind a client interface). The ESP32 does no vision. |
| D3 | Phone/cloud ↔ board transport | **HTTPS long-poll + ack**. No MQTT broker. |
| D4 | What "the cloud" physically is | Laptop + tunnel (`cloudflared`/`ngrok`) during build; hosted backend for the demo; phone hotspot as fallback. |
| D5 | Access model | **Rotating PIN owned by the board**: generated on the ESP32, hashed in NVS, validated on the ESP32, single-use, expiring, sent to Telegram by the ESP32. |
| D6 | Failure policy | **Fail closed + notify.** Any vision/network/backend error keeps the box locked and tells the owner why. |
| D7 | Notification + admin channel | **Telegram**: board sends the PIN + text; relay sends photos; relay polls admin commands. |
| D8 | Deliverable scope | Working demo + minimal authenticated admin + runbook/demo script. No multi-box, OTA, provisioning UI, or production auth. |
| D9 | Admin dashboard | `/admin`: stats, capture history, PIN rotate/revoke, lockout clear, 15-min face-skip, and a config-gated, audited **emergency open**. See §16. |
| D10 | Page hosting | **Optional**: the ESP32 serves the static phone terminal behind a named TLS-terminating tunnel; the relay keeps `/api`, `/admin`, vision, and evidence. Default/fallback: relay-hosted page. See §3.4 and §6. |

### D5 interpretation (explicit)

"Rotating PIN" = **one PIN per delivery**, and the **ESP32 is the authority**:

- Generated with `esp_random()` (hardware RNG); 6 digits.
- Hashed with a per-PIN salt and stored in NVS (PBKDF2-HMAC-SHA256; see §4.4).
- Valid for `PIN_TTL_MIN` (default 120) and **single-use**.
- Issued on demand (`/newpin`); issuing a new one **revokes** the previous.
- The plaintext PIN leaves the board exactly once: in a Telegram `sendMessage` to the admin chat. It is never logged, never sent to the relay, never stored in SQLite.

> Variant, not selected: a scheduled TOTP-style PIN. Small change to the board's `pin_store` module; worse fit for "PIN for this delivery."

---

## 1. Authority split

| Responsibility | Owner | Rationale |
|---|---|---|
| PIN generate / hash / store / validate | **ESP32** | Security core; survives cloud/network compromise at rest. |
| Attempt counter + lockout | **ESP32** | Enforced where the secret lives. |
| PIN expiry + single-use | **ESP32** (SNTP + NVS) | No clock authority needed elsewhere. |
| PIN delivery to owner | **ESP32 → Telegram** | PIN never transits or rests in the relay. |
| Relay actuation, watchdog, dedupe | **ESP32** | Local safety. |
| HTTPS phone page | **Relay** | `getUserMedia` requires a trusted HTTPS origin. |
| Face presence check | **Relay → cloud API** | Board has no camera and no PSRAM for vision. |
| Image storage + photo notifications | **Relay** | The bytes already exist there. |
| Admin command intake | **Relay** | One `getUpdates` poller per bot. |
| Attempt/lockout *reporting* | **Relay** | It has the photo for the alert. |

**Trust boundary:** the relay sees the PIN in transit (the phone cannot reach the board over a trusted HTTPS origin). Board-side hashing protects the PIN at rest and across deliveries, not against a fully compromised relay mid-request. See §7.3 for the optional E2E hardening.

---

## 2. What changed, and why

| Earlier design | v2.1 | Reason |
|---|---|---|
| MQTT broker | HTTPS long-poll + ack | One less service, per-device auth, ack/heartbeat. |
| Static PIN in backend + ESP32 NVS | **Board-generated rotating PIN**, hash in NVS, relay never stores it | D5; embedded-centric; removes the second source of truth. |
| `delay(5000)` in MQTT callback | Non-blocking `millis()` state machine | v1 dropped the connection mid-unlock. |
| Trusted `duration_ms` | Clamped 1000–8000 ms on relay **and** board | Solenoid burn-out. |
| Fire-and-forget publish | Command id + TTL + dedupe + ack | No replay, no double-open, honest UI. |
| Unauthenticated `/update-pin` | Admin via Telegram allowlist + `ADMIN_TOKEN`; PIN authority on board | v1 was a remote takeover. |
| Relay stored PIN hashes | Relay stores **no** PIN material | Board owns the secret. |
| Board sent nothing | Board sends the PIN to Telegram itself | D5; PIN stays out of the relay. |

---

## 3. Architecture

```
┌───────────────────────────────────────────────────────────────┐
│ Phone web terminal (served by relay over HTTPS)                │
│  - live mirrored preview, 6-digit keypad                      │
│  - capture frame → multipart POST                             │
└───────────────────┬───────────────────────────────────────────┘
                    │ POST /api/v1/unlock-request {pin, image}
                    ▼
┌───────────────────────────────────────────────────────────────┐
│ Relay — FastAPI, single worker, SQLite                        │
│  - serves the web app (same origin, no CORS)                  │
│  - vision client (cloud, + mock)                              │
│  - per-box command queue + ack correlation (asyncio Futures)  │
│  - Telegram poller (admin) + photo/text alerts                │
│  - stores NO PINs                                              │
└───────┬───────────────────────────────────────┬───────────────┘
        │ long-poll GET /commands               │ HTTPS
        │ POST /ack (verdicts + results)         ▼
        ▼                                 ┌───────────────────┐
┌───────────────────────────────────────┐ │ Telegram Bot API  │
│ ESP32 DevKit V1 — security core        │ │  relay: photos    │
│  - PIN generate / hash / NVS / verify  │ │  board: PIN text  │
│  - attempts, lockout, expiry, single-  │ └───────────────────┘
│    use                                 │
│  - Telegram sendMessage (PIN)          │ ┌───────────────────┐
│  - command dedupe, relay watchdog      │ │ Cloud Vision API  │
│  - non-blocking WiFi/poll/actuate loop │ │ (Sightengine)     │
└───────────────────────────────────────┘ └───────────────────┘
```

### 3.1 Courier flow (two round trips)

1. Owner sends `/newpin` → relay queues `issue_pin` → **board generates the PIN**, stores the hash, and sends the PIN to the owner via Telegram.
2. Courier enters the PIN on the phone and taps OK.
3. Phone → relay `POST /unlock-request {pin, image}`.
4. Relay → board `verify_pin {pin, request_id}`; board replies `{pin_ok, locked_out, attempts_left}`.
5. If `pin_ok` is false → relay rejects (and sends a photo alert once the board reports lockout).
6. If `pin_ok` is true → relay calls vision:
   - error/timeout → `VISION_UNAVAILABLE` (fail closed, alert);
   - zero faces → `NO_FACE` (alert with photo);
   - face present → relay queues `unlock` → board actuates → board acks → relay sends the success photo.
7. Phone shows "Unlocked" only after the board's unlock ack.

### 3.2 Admin flow

- Telegram (primary): `/newpin [ttl_min]`, `/revoke`, `/status`, `/help`. Only `TELEGRAM_ADMIN_CHAT_ID`.
- HTTP (testing/automation): `POST /api/v1/admin/issue-pin` / `/revoke`, `Authorization: Bearer $ADMIN_TOKEN`.
- The relay *forwards* admin intent and reports the board's ack. The PIN message itself comes from the board.

### 3.3 Device loop

`WiFi (bounded) → SNTP (bounded) → GET /commands?wait=20 → dispatch → POST /ack → repeat`.
Polling doubles as heartbeat; the relay records `last_seen` on each poll.

### 3.4 Optional page-host split (D10)

The relay-hosted page is the default. Optionally, the ESP32 serves only the static terminal:

```
Phone ── HTTPS ──► named cloudflared tunnel ──┬─ /, /app.js, /style.css ──► ESP32 :80
                                              ├─ /api/* ─────────────────► relay :8000
                                              ├─ /admin* ────────────────► relay :8000
                                              └─ /healthz ───────────────► relay :8000
```

- One HTTPS origin means the camera works and there is no CORS.
- The phone still posts `pin + image` to `/api/v1/unlock-request`; the relay stores the image and runs vision.
- The ESP32 never receives, forwards, or stores image bytes; the PIN authority and command flow are unchanged.
- The admin dashboard remains on the relay (dynamic, DB-backed, evidence).
- A quick tunnel cannot path-route; without a named tunnel, keep the relay-hosted page.

---

## 4. ESP32 specification (security core)

### 4.1 Stack

PlatformIO, `board = esp32doit-devkit-v1`, Arduino framework. Libraries: **ArduinoJson v6 (pinned)**, built-in `WiFi`, `WiFiClientSecure`, `HTTPClient`, `Preferences`, `mbedtls` (for PBKDF2/HMAC), `esp_random.h`. No `PubSubClient`. An optional `esp32s3` env builds the same production image for the ESP32-S3 N16R8 (`board = esp32-s3-devkitc-1`, `qio_opi`, native USB-JTAG); the default env stays the DevKit V1.

A separate **bench-only** env `testbench` adds the 5×4 keypad, 16×2 I2C LCD, and active buzzer and exercises each peripheral plus the existing protocol. The current bench target is an **ESP32-S3 N16R8** with native USB-JTAG (`/dev/ttyACM0`, `board = esp32-s3-devkitc-1`, `qio_opi`); its pin map avoids USB 19/20, strapping 0/3/45/46, and flash/PSRAM 26–37. It is excluded from the production image and must never print or display a PIN; see the runbook.

### 4.2 Command handlers

| Type | Payload | Result (in ack) |
|---|---|---|
| `issue_pin` | `{ "ttl_min": 120 }` | `{ "issued": true, "expires_at": <epoch or 0> }` — **no PIN in the ack** |
| `verify_pin` | `{ "pin": "482913", "request_id": "r_…" }` | `{ "pin_ok": true/false, "locked_out": bool, "attempts_left": n }` |
| `unlock` | `{ "duration_ms": 5000 }` | `{ "actuated": true, "duration_ms": 5000 }` |
| `revoke_pin` | `{}` | `{ "revoked": true }` |
| `status` | `{}` | `{ "pin_active": bool, "used": bool, "expired": bool, "locked_out": bool, "time_synced": bool, "uptime_s": n, "rssi": n }` |

Ack envelope: `{ "command_id": "c_…", "status": "ok"|"error", "result": {…} }`.

### 4.3 PIN lifecycle (NVS namespace `smartbox`)

| Key | Type | Meaning |
|---|---|---|
| `pin_hash` | bytes (32) | PBKDF2 output |
| `pin_salt` | bytes (16) | per-PIN salt |
| `pin_created` | u64 | epoch seconds (0 if time unsynced) |
| `pin_expires` | u64 | epoch seconds (0 = no expiry) |
| `pin_used` | u8 | single-use flag |
| `fail_count` | u8 | consecutive failures |
| `lockout_until` | u64 | epoch seconds (0 = none) |

- **Issue:** clear active PIN; generate 6 digits with rejection-sampled `esp_random()`; store hash/salt; reset `used`, `fail_count`, `lockout_until`; send the plaintext PIN to Telegram; zero the plaintext buffer.
- **Verify:**
  1. If `pin_used` → invalid.
  2. If `lockout_until > now` → `locked_out`.
  3. If `pin_expires > 0 && now > pin_expires` → invalid.
  4. Recompute PBKDF2 from the candidate and the stored salt; constant-time compare.
  5. On match: `pin_used = 1`, `fail_count = 0`; return `pin_ok`.
  6. On mismatch: `fail_count++`; if `>= MAX_ATTEMPTS` set `lockout_until = now + LOCKOUT_MIN*60` and reset `fail_count`; persist.
- **Revoke:** clear `pin_hash`/`pin_salt`/`pin_used`.

### 4.4 Hashing

- PBKDF2-HMAC-SHA256, 16-byte salt, 10 000 iterations (tune on hardware to < ~300 ms; the PIN's 10⁶ search space is the real ceiling, so iterations are only a speed bump).
- `mbedtls_pkcs5_pbkdf2_hmac` (mbedTLS 2.28, ESP32 core 2.x) or `_ext` (mbedTLS 3.x, core 3.x). Write a small `ct_memcmp`; do not use `memcmp`.
- Benchmark once on the board and record the number in the runbook.

### 4.5 Time

- `configTime(0, 0, "pool.ntp.org", "time.nist.gov")` after Wi-Fi; poll `time(nullptr)` with a bounded wait.
- If the clock is unsynced: `pin_expires = 0` (no expiry) but **single-use still applies**. This keeps the demo working offline without pretending expiry is enforced.
- Report `time_synced` in `status`.

### 4.6 Telegram (board → owner)

- `POST https://api.telegram.org/bot<token>/sendMessage`, JSON body `{chat_id, text}`.
- Pin the Telegram root CA in `firmware/src/telegram_root_ca.h` and the relay/Cloudflare CA in `firmware/src/tls_roots.h`; `setInsecure()` only under `#define DEV_INSECURE_TLS 1` in `secrets.h`.
- **Never log the request URL** (it contains the bot token).
- Text only. Photos are the relay's job (see §15).

### 4.7 State machine (no blocking calls)

```
BOOT ─► WIFI (bounded retries/backoff) ─► SNTP (bounded)
     ─► POLL ──(command)──► DISPATCH ──► (ACTUATE) ──► ACK ──► POLL
        └─(none/error)──────────────────────────────────────► POLL
```

- `POLL`: `HTTPClient` GET `/api/v1/box/{id}/commands?wait=20`, `X-Device-Token`, timeout 30 s.
- `ACTUATE`: clamp to `[1000, 8000]`; drive the relay to its active level; hard cutoff at `MAX_ON_MS + 500`; then safe level.
- `ACK`: POST `/ack`; retry with bounded backoff until accepted or the command TTL passes.
- Dedupe: ring buffer of the last 8 command ids; a seen id → ack without re-acting.
- Boot: drive the relay to its **inactive** level before anything else; honor `RELAY_ACTIVE_LOW`.

### 4.8 Config

`include/config.h` (committed) + `include/secrets.h` (gitignored):

```cpp
#define RELAY_PIN        18
#define RELAY_ACTIVE_LOW 1      // bench-verify before trusting
#define POLL_WAIT_S      20
#define HTTP_TIMEOUT_MS  30000
#define UNLOCK_MIN_MS    1000
#define UNLOCK_MAX_MS    8000
#define PIN_LEN          6
#define PIN_TTL_MIN      120
#define MAX_ATTEMPTS     3
#define LOCKOUT_MIN      5
#define CMD_DEDUPE_SLOTS 8
// secrets.h: WIFI_SSID, WIFI_PASS, API_BASE, BOX_ID, DEVICE_TOKEN,
//            TELEGRAM_BOT_TOKEN, TELEGRAM_ADMIN_CHAT_ID
```

---

## 5. Relay specification

### 5.1 Stack

Python 3.11+, FastAPI, uvicorn (single worker), pydantic v2 / pydantic-settings, `httpx` (async), `aiosqlite`, `python-multipart`. No SQLAlchemy, no `requests` in async handlers, no PIN hashing.

### 5.2 Endpoints

#### `POST /api/v1/unlock-request`

`multipart/form-data`: `pin` (string), `image` (JPEG, ≤ 5 MB).

```json
{ "success": true, "command_id": "c_…", "box_acked": true }
```

Failure: HTTP 200 with `{ "success": false, "reason": "<CODE>" }`; 429 only for lockout.

Reason codes: `INVALID_PIN`, `LOCKED_OUT`, `NO_FACE`, `VISION_UNAVAILABLE`, `BOX_OFFLINE`, `BAD_REQUEST`.

Server-side ordering: validate input → `verify_pin` to board → vision → `unlock` to board.

#### `GET /api/v1/box/{box_id}/commands?wait=20`

Header `X-Device-Token`. Long-poll (≤ 25 s). Returns `{ "server_time": <epoch>, "command": null | {id, type, payload} }`. Commands older than `COMMAND_TTL_S` are discarded. One in-flight command per box.

#### `POST /api/v1/box/{box_id}/ack`

Header `X-Device-Token`. Body `{ "command_id", "status", "result": {…} }`. Idempotent; resolves the waiting Future.

#### `POST /api/v1/admin/issue-pin` / `POST /api/v1/admin/revoke`

`Authorization: Bearer $ADMIN_TOKEN`. These enqueue board commands and wait for the ack. **Do not return the PIN** — the board sends it to Telegram.

#### `GET /healthz`

`{ "status": "ok", "box_online": bool, "pin_active": bool }` (no secrets).

### 5.3 Command correlation

Each enqueued command gets a `command_id`. The relay keeps `{command_id: asyncio.Future}` for requests that need a verdict. The ack handler sets the Future. Timeouts per operation:

| Wait | Default |
|---|---|
| `VERIFY_TIMEOUT_S` | 15 |
| `UNLOCK_TIMEOUT_S` | 15 |
| `ISSUE_TIMEOUT_S` | 20 |

Timeout → `BOX_OFFLINE` (fail closed). No rollback dance needed: the board marks the PIN used only on a successful verify, which the relay has already received.

### 5.4 Vision client (`vision.py`)

```python
@dataclass
class VisionResult:
    faces: int
    error: str | None = None   # transport/timeout/API error, distinct from faces == 0
```

- Sightengine `POST /1.0/check.json`, `models=faces`, multipart `media=(filename, bytes, mime)`, timeout 8 s, one retry.
- Verify the live response shape before shipping.
- `VISION_MOCK=off|face|no_face|error`.
- Never log image bytes; evidence is persisted per `EVIDENCE_MODE` (default `success_and_security`) under `EVIDENCE_DIR`, admin-only, and pruned by `EVIDENCE_RETENTION_DAYS`.

### 5.5 Telegram (`telegram.py`)

- **Poller:** background task, `getUpdates` long-poll, offset at `data/tg_offset`. Only the relay polls (avoids offset conflicts with the board). Ignore non-admin chats.
- **Commands:** `/newpin [ttl_min]` → `issue_pin`; `/revoke` → `revoke_pin`; `/status` → `status` + relay health; `/help`.
- **Alerts:** unlock success (photo), no-face (photo), vision failure, lockout (photo), box offline, ack failure.
- Notifications are best-effort; a Telegram failure must never turn a successful unlock into an error or roll back state.

### 5.6 Storage (SQLite `data/smartbox.db`) — no PIN material

```sql
CREATE TABLE events (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  ts INTEGER NOT NULL, type TEXT NOT NULL, box_id TEXT, detail TEXT
);
CREATE TABLE acks (
  command_id TEXT PRIMARY KEY, box_id TEXT NOT NULL,
  status TEXT NOT NULL, result TEXT, acked_at INTEGER NOT NULL
);
CREATE TABLE devices (
  box_id TEXT PRIMARY KEY, token_hash TEXT NOT NULL, last_seen INTEGER
);
```

Timestamps: Unix seconds UTC. IDs: `c_`/`r_` + uuid4 hex.

### 5.7 Config

| Var | Default | Notes |
|---|---|---|
| `BOX_ID` | `box01` | |
| `ADMIN_TOKEN` | — | required |
| `DEVICE_TOKEN` | — | required |
| `TELEGRAM_BOT_TOKEN` | — | required (shared with board) |
| `TELEGRAM_ADMIN_CHAT_ID` | — | required |
| `VISION_PROVIDER` | `sightengine` | |
| `SIGHTENGINE_USER` / `SIGHTENGINE_SECRET` | — | unless mock |
| `VISION_MOCK` | `off` | `face` / `no_face` / `error` |
| `VERIFY_TIMEOUT_S` / `UNLOCK_TIMEOUT_S` / `ISSUE_TIMEOUT_S` | `15` / `15` / `20` | |
| `COMMAND_TTL_S` | `60` | |
| `UNLOCK_DEFAULT_MS` | `5000` | |
| `UNLOCK_MIN_MS` / `UNLOCK_MAX_MS` | `1000` / `8000` | clamp |
| `EVIDENCE_MODE` | `success_and_security` | `off` / `all` / `success_and_security` |
| `EVIDENCE_DIR` | `data/evidence` | admin-only captures |
| `EVIDENCE_RETENTION_DAYS` / `EVIDENCE_MAX_MB` | `7` / `500` | retention |
| `ALLOW_EMERGENCY_OPEN` | `false` | break-glass gate |
| `DISPLAY_TZ` | server local | stats day/week bounds |

---

## 6. Web terminal

- **Default:** served by the relay at `/` (`StaticFiles`), same origin → no CORS; tunnel provides HTTPS.
- **Optional (D10):** the ESP32 serves the same static terminal from PROGMEM; the named tunnel routes `/api` and `/admin` to the relay, so the phone still sees one HTTPS origin. The board never handles image bytes.
- Live mirrored front-camera preview; explicit message if `getUserMedia` fails (HTTPS/permission).
- If the page is opened over plain HTTP on the board's LAN IP, it must refuse camera use and tell the operator to use the HTTPS tunnel.
- 6-digit keypad, masked display, CLR/OK; disable OK while in flight.
- On submit: wait for `readyState >= 2`, draw the frame, `canvas.toBlob('image/jpeg', 0.85)`, POST.
- Map reason codes to human text; show "Unlocked" **only when `box_acked == true`**.
- Stop camera tracks after a terminal state; restart on next interaction.
- Vanilla JS, no build step. The ESP32 asset header is generated by `scripts/build_web_assets.py`.

---

## 7. Security model

### 7.1 Rules

| Asset | Rule |
|---|---|
| Delivery PIN | Generated/hashed/validated on the board. Plaintext exists only in RAM and one Telegram message. |
| Board NVS | Stores hash + salt + lifecycle flags; not the PIN. |
| Relay | Sees the PIN in transit for `verify_pin`; never logs, stores, or returns it. |
| Device token | `X-Device-Token`, constant-time compare. |
| Admin | Telegram chat-id allowlist and/or `ADMIN_TOKEN`; no public admin route. |
| Commands | Unique id + TTL + board dedupe. |
| Unlock duration | Clamped on relay **and** board; hardware fuse last. |
| Vision failure | Fail closed; never equal to "face present". |
| Secrets | `.env` / `secrets.h` only; `.example` committed. |
| Images | Persisted per `EVIDENCE_MODE` (default `success_and_security`), admin-only, pruned by `EVIDENCE_RETENTION_DAYS`; served only through the authenticated evidence route. |
| Logs | No PINs, tokens, image bytes, or Telegram URLs. |

### 7.2 Accepted demo limitations

Presence-only spoofing, a single admin, a single box, and a shared bot token across board and relay.

### 7.3 Optional hardening (not in scope)

End-to-end PIN encryption: the phone encrypts the PIN with the board's public key (pinned in the web app); the relay forwards ciphertext only. Removes the relay from the PIN's trust boundary at the cost of key provisioning and ESP32 asymmetric crypto.

---

## 8. Failure matrix (fail closed)

| Condition | Unlock? | Phone sees | Owner notified |
|---|---|---|---|
| Wrong PIN | No | `INVALID_PIN` | No (until lockout) |
| PIN expired / used / revoked | No | `INVALID_PIN` | No |
| Board lockout active | No | `LOCKED_OUT` (429) | `SECURITY_ALERT` ×1 (photo) |
| Board offline during verify | No | `BOX_OFFLINE` | `BOX_OFFLINE_ALERT` |
| Vision timeout / 5xx / auth | No | `VISION_UNAVAILABLE` | `VISION_ERROR` |
| Zero faces | No | `NO_FACE` | `NO_FACE_ALERT` (photo) |
| Unlock ack timeout/error | No | `BOX_OFFLINE` | `ACK_FAILED` |
| Command older than TTL | No | — | Not delivered |
| Duplicate command id | One actuation | — | — |
| Telegram down | Unlock proceeds | unchanged | lost (logged) |

---

## 9. Repo layout (target)

```
backend/
  app/
    main.py        # app factory, lifespan, static mount
    config.py
    api.py         # courier routes
    admin.py       # /admin API: stats, actions, evidence
    auth.py        # admin session + CSRF
    evidence.py    # capture persistence + retention
    service.py     # box orchestration, courier flow, stats, alerts
    timeutil.py    # display timezone, day/week bounds
    db.py          # aiosqlite, schema
    commands.py    # per-box queue, TTL, ack correlation
    vision.py      # cloud presence + mock
    telegram.py    # admin poller + alerts
  tests/
  requirements.txt
  .env.example
firmware/
  platformio.ini
  include/config.h
  include/secrets.h.example
  include/testbench_pins.h # bench-only S3 pin map (keypad/buzzer/LCD/relay)
  src/main.cpp
  src/testbench_main.cpp   # bench-only device/functionality tests (`-e testbench`, ESP32-S3)
  src/pin_store.cpp|h    # generate/hash/NVS/verify/lockout
  src/telegram_client.cpp|h
  src/telegram_root_ca.h  # pinned Telegram CA (production)
  src/tls_roots.h         # pinned relay CA (production)
  src/protocol.cpp|h     # command dispatch, dedupe
  src/web_server.cpp|h   # static terminal (optional D10 page host)
  src/web_assets.h       # generated from web terminal
web/
  index.html, app.js, style.css          # courier terminal
  admin.html, admin.js, admin.css        # admin dashboard
scripts/
  fake_box.py             # implements board semantics for E2E
  build_web_assets.py     # web terminal -> firmware/src/web_assets.h
  issue_pin.sh
docs/
  runbook.md, demo-script.md
  cloudflared.example.yml # named tunnel path routing for D10
AGENTS.md
smart_parcel_box_plan_v2.md
```

---

## 10. Environments

- **Dev:** `uvicorn app.main:app --app-dir backend --reload --port 8000` + `cloudflared tunnel --url http://localhost:8000`. Phone and board both use the tunnel URL (phone requires HTTPS).
- **Optional ESP32 page host (D10):** a named tunnel with path ingress (`docs/cloudflared.example.yml`): `/api`, `/admin`, `/healthz` → relay; everything else → ESP32 :80. Set `COOKIE_SECURE=true`; the board's `API_BASE` is the same public origin.
- **Demo:** hosted container with a persistent volume for `data/smartbox.db`, or laptop + tunnel.
- **Network rehearsal:** venue Wi-Fi and phone hotspot (laptop + board on hotspot) both tested.
- **Single process:** the command queue and Futures are in-memory; run exactly one uvicorn worker. Multi-worker needs Redis — out of scope.

---

## 11. Build phases

| Phase | Deliverable | Acceptance |
|---|---|---|
| P0 | Hardware bench | Relay polarity confirmed; solenoid fires from serial (`-e testbench` menu 4); diode + separate 5 V; no brownout on Wi-Fi TX. |
| P1 | Relay + fake box | Backend skeleton, `/healthz`, admin issue/revoke, Telegram; `scripts/fake_box.py` implements board semantics; unit tests pass. |
| P2 | Board security core | PIN generate/hash/NVS/verify/lockout/expiry; Telegram PIN send; actuation; poll + ack. |
| P3 | Web terminal | HTTPS page, preview, capture, reason mapping; stub vision. Default relay-hosted; optional ESP32 static host behind a named tunnel (D10). |
| P4 | Vision + full flow | Real Sightengine + mocks; two-round-trip unlock; all §8 branches. |
| P5 | Admin + notifications | Telegram `/newpin`, `/revoke`, `/status`; photo alerts; PIN delivery from board. |
| P6 | Hardening + rehearsal | Demo script passes twice; runbook; secrets check; fallback network tested. |

---

## 12. Demo script / acceptance criteria

> If using D10 (ESP32 page host), open the named-tunnel URL. `/` is served by the board; `/api` and `/admin` are the relay. If using the default, open the relay tunnel URL.

1. Power on: relay de-energized; serial shows Wi-Fi + SNTP + first poll (and `[web] static terminal on :80` in D10 mode).
2. `/newpin` → **the board** sends a PIN + expiry to Telegram.
3. Enter PIN + show face → board verifies, relay checks vision, board unlocks → phone shows "Unlocked" after ack; owner gets a photo.
4. Wrong PIN ×3 → board locks out; relay sends one security alert with a photo; correct PIN rejected during cooldown.
5. Correct PIN, cover camera → `NO_FACE`, no unlock, owner notified.
6. `VISION_MOCK=error` → `VISION_UNAVAILABLE`, no unlock, distinct alert.
7. `/revoke` → the old PIN is rejected immediately.
8. Power-cycle the board → the PIN and lockout state persist in NVS.
9. Disconnect the box → `BOX_OFFLINE`; no late unlock after command TTL.
10. Replay a captured `command_id` → exactly one actuation.
11. Let a PIN expire → rejected; a fresh `/newpin` works.

---

## 13. Risks & mitigations

| Risk | Mitigation |
|---|---|
| Relay module active-low | `RELAY_ACTIVE_LOW` + P0 bench check; safe boot level. |
| Solenoid brownout | Separate 5 V feed + bulk cap; clamp + fuse. |
| PBKDF2 too slow on ESP32 | Benchmark; tune iterations (10k default); still constant-time. |
| NVS wear from failure writes | Acceptable for a demo; note wear-leveling. |
| Vision quota/outage | `VISION_MOCK`, 8 s timeout, fail closed. |
| Tunnel URL changes / NAT | Named tunnel or hosting; hotspot fallback. |
| ESP32 TLS memory | Sequential TLS clients (poll vs Telegram), pinned CA, 30 s timeout. |
| Two Telegram senders, one poller | Only the relay polls `getUpdates`; board only sends. |
| Double-open from retries | Board single-use + relay command TTL + dedupe. |
| ESP32 static host starves the long-poll | Serve GET-only assets from PROGMEM in a separate FreeRTOS task; relay-hosted page remains the fallback. |
| Quick tunnel cannot path-route | Use a named tunnel for D10; otherwise use the relay-hosted page. |
| Tunnel connector host down | Page/API unavailable; the board keeps its PIN state. Use the relay-hosted page on a separate tunnel or restore the connector. |

---

## 14. Out of scope

Face recognition/enrollment, liveness, multi-box, OTA, provisioning portal, MQTT, native app, production auth (OAuth/mTLS), HA storage, E2E PIN encryption.

---

## 15. Appendix — why photos stay on the relay

**Can the ESP32 send the picture?** It can *forward* a small photo, but it cannot originate one and should not be the path.

- **No camera** on the DevKit V1; the phone must capture. "Via ESP32" means forward only.
- **Getting bytes to the board:** the phone page must be HTTPS for `getUserMedia`; an HTTPS page cannot POST to the board's HTTP/self-signed endpoint (mixed content). The default page is served by the relay. If the board serves the static page (D10), it must be behind a TLS-terminating named tunnel or a valid certificate; a LAN HTTP/self-signed page will not get camera access. In both modes the image goes **phone → relay**, never through the board.
- **Memory:** no PSRAM. A 40–100 KB JPEG + TLS (~40–50 KB) + multipart is tight; streaming and a 320×240 q0.5 (~15–25 KB) image help but risk fragmentation. Two large TLS uploads per unlock (vision + Telegram) take 5–10 s and are fragile.
- **What the board can do:** send the **text** PIN and small status messages to Telegram (implemented here); that is a small TLS POST and fits comfortably. It can also serve the static terminal page from PROGMEM (D10); that is read-only text, not image handling.
- **When to revisit:** an **ESP32-S3 with PSRAM** (or ESP32-CAM) can forward photos comfortably and can even run on-device face detection with ESP-DL — at which point the phone/relay split changes.

---

## 16. Admin dashboard (v2.2 addition)

**Route:** `/admin`, served same-origin by the relay. The courier terminal remains at `/` (or is served by the ESP32 in D10 mode). One page, vanilla JS, no build step. The admin dashboard always stays on the relay.

### 16.1 Layout

- **Status strip:** box online/offline (poll age), PIN active/expired/used, lockout, firmware uptime/RSSI, last unlock.
- **KPI cards:** opens today, opens this week, failed attempts (7 d), no-face rejections (7 d), emergency opens, last unlock.
- **14-day opens chart:** inline SVG bars, no chart library.
- **Actions:** issue new PIN · revoke PIN · clear lockout · skip face check (15 min) · **emergency open** (danger).
- **Tabs:** captures (gallery) and events (audit table).
- Auto-refresh every 15 s, paused when the tab is hidden.

### 16.2 Metrics

The relay is the source of truth (it sees every request). Standardized event types:

`unlock_success`, `unlock_ack_failed`, `pin_invalid`, `pin_locked_out`, `no_face`, `vision_error`, `box_offline`, `emergency_open`, `face_override_on/off`, `pin_issued`, `pin_revoked`, `lockout_cleared`, `admin_login`, `admin_logout`.

- *Open* = successful unlock **ack** from the board, not a queued command.
- *Today* = since local midnight; *this week* = since local Monday 00:00. Timezone from `DISPLAY_TZ` (default server local).
- Emergency opens are counted separately and included in the total.

### 16.3 Capture history

Images are persisted for admin review (new default `EVIDENCE_MODE=success_and_security`; also `all` or `off`):

- Save on arrival under `data/evidence/<YYYYMMDD>/<event_id>.jpg`; attach the outcome afterwards.
- Table `evidence(id, event_id, ts, outcome, path, bytes, mime)`.
- Gallery: CSS-scaled thumbnail, timestamp, outcome badge, click to enlarge. No extra dependency.
- Retention: `EVIDENCE_RETENTION_DAYS=7`, `EVIDENCE_MAX_MB=500`; background pruner.
- Served only via the authenticated `/api/v1/admin/evidence/{id}` route with `Cache-Control: no-store`; never a static path.

### 16.4 Recovery controls — two tiers, not one button

| Control | Bypasses | Use case | Guardrails |
|---|---|---|---|
| **Skip face check (15 min)** | Camera/vision only; PIN still required | Vision API down, camera broken | Time-boxed, auto-expires, logged, Telegram alert |
| **Emergency open** | PIN **and** camera | Lost PIN, board-side blockage, demo recovery | Typed confirmation (`OPEN`) + reason, rate limit (1 / 5 min, 3 / h), `ALLOW_EMERGENCY_OPEN` gate, logged, Telegram alert |
| **Issue / revoke PIN, clear lockout** | — | Rotate or reset | Logged; new PIN still delivered by the board to Telegram |

- **If the board is offline, none of these work**; the page must say "Box offline — use the physical key."
- Emergency open uses a distinct `emergency_unlock` command (board logs it differently) and is config-gated off by default.
- **The page never displays a PIN** (invariant #2); "force reset PIN" means the board generates one and sends it to Telegram.

### 16.5 Auth & security

- Login exchanges `ADMIN_TOKEN` (constant-time) for a signed, `HttpOnly`, `Secure`, `SameSite=Strict` session cookie (12 h). Token never reaches `localStorage` or the URL.
- POSTs require a CSRF token issued with the session.
- Login rate-limited; destructive actions write an `events` row with IP + reason and send a Telegram alert.
- Evidence requires the session; no public/static exposure.

### 16.6 Endpoints

| Method | Path | Purpose |
|---|---|---|
| POST | `/api/v1/admin/login` · `/logout` | Session |
| GET | `/api/v1/admin/session` | Auth state + CSRF token |
| GET | `/api/v1/admin/stats` | KPIs + daily series |
| GET | `/api/v1/admin/status` | Live board `status` (or last known) |
| GET | `/api/v1/admin/events` | Paginated/filterable audit |
| GET | `/api/v1/admin/evidence` · `/evidence/{id}` | Capture list + image |
| POST | `/api/v1/admin/issue-pin` · `/revoke-pin` · `/clear-lockout` | Rotate/reset |
| POST | `/api/v1/admin/face-override` | 15-min face-skip window |
| POST | `/api/v1/admin/emergency-open` | Break-glass |

All actions enqueue board commands through `commands.py`, inheriting TTL, dedupe, and timeouts.

### 16.7 Board changes

- Accept `emergency_unlock` (actuation alias with a distinct serial log) and `clear_lockout`.
- `status` already exposes PIN/used/expired/locked-out/uptime/RSSI.
- No image handling (invariant #10).

### 16.8 Files & defaults

`backend/app/admin.py`, `auth.py`, `evidence.py`; `web/admin.html`, `admin.js`, `admin.css`; DB schema additions.

Defaults: server-local timezone, Monday week start; evidence `success_and_security`, 7-day retention, 500 MB cap; new PIN Telegram-only; emergency open enabled for the demo via env flag with confirmation + reason + rate limit + alert; face-skip is a 15-minute window, never permanent.

