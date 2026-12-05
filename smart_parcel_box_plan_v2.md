# Smart Parcel Box — Implementation Plan v2.2

Status: locked for the Node.js + Next.js implementation.

## 1. Goal

สร้างกล่องรับพัสดุที่คนส่งของเปิดได้ด้วย rotating PIN และการตรวจ human-face
presence โดยเจ้าของดูสถานะตู้และเหตุการณ์จากหน้าเว็บได้

## 2. Stack

| Layer | Technology |
|---|---|
| Device adapter | ESP32 or any service that follows the contract |
| Central API Hub | Node.js 20+, native HTTP/fetch/crypto/fs |
| Owner/admin UI | Next.js App Router + TypeScript |
| Courier terminal | Vanilla HTML/CSS/JS, optionally served by ESP32 |
| Runtime state | JSON file under `data/`, no secret/PIN material |
| Transport | HTTPS long-poll + ack |

No second backend runtime and no MQTT.

## 3. Authority split

- The device adapter owns device-specific behavior such as PIN, lockout, sensors, and actuation.
- The Node API Hub queues commands, authenticates devices, receives ack/telemetry, and exposes owner APIs.
- The API Hub does not require the adapter to be an ESP32 or know its internal protocol.
- Next.js renders the owner/admin dashboard and proxies `/relay-api` to Node.
- Face-presence detection runs in the mobile camera webpage with MediaPipe; the webpage sends the boolean result and short-lived camera snapshots to the relay. The relay keeps only the latest snapshot in memory for the authenticated Dashboard, and firmware never handles image bytes. The PIN itself is typed on the board keypad; the camera page has no PIN input, so the PIN never passes through the browser. The page turns the camera on when a PIN entry starts and stops the stream when the board reports a successful unlock.

## 4. Security invariants

1. The board remains the PIN authority and sends a PIN only in a short-lived,
   authenticated notification request to the central relay; the relay forwards
   it immediately to Telegram and never persists, logs, returns, or displays it.
2. Node never creates or stores a PIN; the notification request is transient and
   is not part of runtime state, events, telemetry, or acknowledgements.
3. Device routes require `X-Device-Token`.
4. Admin routes require a session cookie with CSRF or a protected bearer token.
5. No-face, camera/model errors, offline state, and unknown state fail closed in the mobile webpage.
6. Unlock duration is clamped to 1000–8000 ms on Node and ESP32.
7. Each command has a unique id, timestamp, TTL, ack, and board dedupe.
8. Emergency unlock is disabled by default, audited, rate-limited, confirmed, and alerted.
9. Telemetry schema is allow-listed and PIN-free.
10. Secrets exist only in `.env` and `firmware/include/secrets.h` examples.

## 5. Node relay API

### Device routes

```text
GET  /api/v1/devices/{device_id}/commands?wait=20
POST /api/v1/devices/{device_id}/ack
POST /api/v1/devices/{device_id}/telemetry
POST /api/v1/devices/{device_id}/pin-notification
```

Telemetry may contain uptime, RSSI, heap, temperature, door, lock, relay,
Wi-Fi, time sync, PIN state, lockout state, firmware version, and a bounded
event name. It must reject unknown fields and never accept PIN material.

### Admin routes

```text
POST /api/v1/admin/login
GET  /api/v1/admin/session
POST /api/v1/admin/logout
GET  /api/v1/admin/status
GET  /api/v1/admin/stats
GET  /api/v1/admin/telemetry
GET  /api/v1/admin/events
POST /api/v1/admin/issue-pin
POST /api/v1/admin/revoke-pin
POST /api/v1/admin/clear-lockout
POST /api/v1/admin/face-override
POST /api/v1/admin/emergency-open
```

Domain failures return HTTP 200 with `{ "success": false, "reason": "CODE" }`;
lockout may use 429 and malformed/auth requests use 4xx.

## 6. Command contract

```json
{ "id": "c_uuid", "type": "status", "payload": {}, "ts": 1730000000 }
```

Supported commands:

- `issue_pin { ttl_min }` → issued/expiry only; never the PIN
- `verify_pin { pin, request_id }` → pin_ok/locked_out/attempts_left
- `unlock { duration_ms }` → actuated/duration_ms
- `emergency_unlock { duration_ms }`
- `revoke_pin {}`
- `clear_lockout {}`
- `status {}`

Ack:

```json
{ "command_id": "c_uuid", "status": "ok", "result": {} }
```

## 7. ESP32 behavior

- Boot relay inactive before network initialization.
- Wi-Fi → SNTP → long-poll → dispatch → ack loop.
- Actuation uses a `millis()` state machine and hard cutoff.
- PBKDF2-HMAC-SHA256 with per-PIN salt is stored in NVS.
- A device adapter posts PIN-free telemetry periodically and on important state changes.
- Lid state comes from an LDR on ADC1; theft detection from an MPU6050 on I2C;
  a dedicated 5 V siren, an RGB PIN LED and a single face LED report alarm,
  PIN and face state.
  Sampling runs in its own task so the long-poll (1 s in the demo live mode,
  20 s headless) cannot blind the alarm.
- The alarm reports `door_open` and a `tamper` event; it never energises the
  relay. Pin map and test steps: `docs/sensors-plan.md`.
- PIN delivery is centralized: the board posts a transient authenticated
  notification request and the Node relay sends the Telegram message.
- Static host serves only whitelisted terminal GET assets.

## 8. Next.js owner UI

The UI is a single-box parcel-box dashboard. It shows only the selected box's
connection, door, lock/PIN state, operational controls, usage summary, and
recent events. It has no smart-home navigation, room grouping, device
management, add-device flow, marketing copy, or raw hardware telemetry cards.
It must not expose PINs or tokens.

Run:

```text
cd server && npm install && npm run dev
cd frontend && npm install && npm run dev
```

## 9. Repository layout

```text
server/index.mjs       Node API Hub
frontend/              Next.js dashboard
firmware/              ESP32 demo (default) and headless images
web/                   Courier terminal assets
scripts/*.mjs          Node fake board and asset generator
docs/                  Operations and demo documentation
```

## 10. Definition of done

- Node API Hub starts on port 8012 and health returns `ok`.
- Next.js build/type-check passes.
- Any device adapter or fake device can poll, receive commands, ack, and post telemetry.
- Dashboard shows online state, door/lock/PIN state, telemetry, stats, and events.
- PIN authority remains on the ESP32.
- Firmware asset header is current.
- Offline, replay, lockout, expiry, and emergency paths are fail-safe.
- No Python source, Python package, or Python command remains in the repository.
