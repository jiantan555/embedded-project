# AGENTS.md

Instructions for coding agents working on the Smart Parcel Box repository.

## Read first

1. `smart_parcel_box_plan_v2.md` is the behavioral source of truth.
2. `docs/runbook.md` and `docs/demo-script.md` define the accepted run flow.
3. `docs/project-overview.html` is the printable 17-page system walkthrough
   (A4 landscape). It is the fastest complete explanation of the system for a
   new agent or reviewer: architecture, authority split, command and PIN
   lifecycles, auth boundaries, persistence, hardware and open issues.
   It is documentation, not a one-off deck — keep it accurate in the same
   change whenever behavior, ports, endpoints, file layout or invariants move.
4. The active application stack is Node.js + Next.js. Python is not part of the repository.

## Project snapshot

The Node relay is the central API hub. It authenticates a device adapter,
queues commands, receives acknowledgements and telemetry, and exposes
owner/admin APIs. The adapter may be an ESP32 or another service; the hub does
not depend on its internal implementation. Next.js is the owner dashboard and
browser terminal layer. This is a demo project, not a shipped product: the
default firmware build is the keypad/LCD menu image used for every hardware
test.

## Non-negotiable invariants

1. The board owns the PIN. The relay must never generate, store, or return a PIN.
2. The PIN leaves the board exactly once, in an authenticated `pin-notification`
   request; the relay forwards it to Telegram immediately and keeps no copy.
3. The relay may see a PIN only in transit (`pin-notification` or `verify_pin`);
   never persist, log, return, display, or acknowledge it.
4. Fail closed. Vision, network, timeout, or unknown-state failures never unlock.
5. Clamp unlock duration to `[1000, 8000]` ms on both relay and board.
6. Firmware remains non-blocking around actuation: no long delays or unbounded loops.
7. The relay is safe at boot and honors active-low relay configuration.
8. Every actuator command has a unique id, TTL, ack, and board-side dedupe.
9. Device APIs require `X-Device-Token`; admin APIs require an authenticated session or `ADMIN_TOKEN` bearer token.
10. Images and vision stay on the relay. The ESP32 serves static assets only and never handles image bytes.
11. No MQTT. Board transport is HTTPS long-poll plus acknowledgements.
12. Secrets live in root `.env` and `firmware/include/secrets.h`; commit only examples.
13. Emergency unlock is disabled by default, requires confirmation/reason, is rate-limited, audited, and alerted.
14. Evidence is private and short-lived; no PIN material is stored with it.

## Repository layout

```text
server/       Node.js relay/API, command queue, sessions, telemetry, local state
frontend/     Next.js owner/admin dashboard and proxy configuration
firmware/     PlatformIO ESP32 security core
web/          Static courier terminal assets served optionally by the board
scripts/      Node.js fake board and firmware asset generator
docs/         Runbook, demo script, test plan, report, slides, ownership map
```

## Commands

```bash
# Backend
cp .env.example .env
cd server
npm install
npm run dev

# Dashboard, in another terminal
cd frontend
npm install
npm run dev

# Checks
node --check server/index.mjs
node --check scripts/soak_test.mjs
node --check scripts/metrics.mjs
node scripts/build_web_assets.mjs --check
npm run lint --prefix frontend
npm run build --prefix frontend

# Fake board
node scripts/fake_box.mjs --device-id device01 --base-url http://localhost:8012 --device-token "$DEVICE_TOKEN" --show-pin

# Soak + metrics (numbers for the report and self-assessment)
node --env-file=.env scripts/fake_box.mjs --base-url http://localhost:8012
node --env-file=.env scripts/soak_test.mjs --hours 24 --interval 30 --out data/soak-24h.csv
node --env-file=.env scripts/metrics.mjs --samples 20

# Printable system deck (17 A4 landscape pages) — verify it still renders and
# stays 17 pages when behavior, ports or endpoints change
google-chrome --headless=new --print-to-pdf=/tmp/overview.pdf docs/project-overview.html
pdfinfo /tmp/overview.pdf | grep Pages

# Firmware (default = demo menu image on the ESP32-S3; -e esp32s3 = headless)
node scripts/build_web_assets.mjs
pio run -d firmware
pio run -d firmware -t upload
pio device monitor -b 115200
```

## Conventions

- Node.js 20+; ESM modules; built-in `http`, `crypto`, `fs`, and `fetch` are preferred before adding dependencies.
- Next.js App Router with TypeScript; keep dashboard same-origin through the `/relay-api` rewrite.
- Store only PIN-free relay state. Never put tokens, PINs, Telegram URLs, or image bytes in logs.
- Use UTC Unix seconds in the relay and stable command/event identifiers.
- Keep the Node relay single-process unless the queue/state design is explicitly changed.
- Firmware uses PlatformIO, ArduinoJson v6, NVS, PBKDF2-HMAC-SHA256, and a `millis()` state machine.

## API contract

- `GET /api/v1/devices/{device_id}/commands?wait=20`
- `POST /api/v1/devices/{device_id}/ack`
- `POST /api/v1/devices/{device_id}/telemetry`
- `GET /api/v1/healthz`
- `POST/GET /api/v1/admin/login|session|logout`
- `GET /api/v1/admin/status|stats|telemetry|events`
- `POST /api/v1/admin/issue-pin|revoke-pin|clear-lockout|face-override|emergency-open`

Domain failures use `{ "success": false, "reason": "STABLE_CODE" }`; lockout
is the only normal 429. Device and admin authentication must remain protected.

## Security checklist for every change

- [ ] No PIN material in Node state, logs, errors, acknowledgements, or UI.
- [ ] No secret committed under `.env` or `secrets.h`.
- [ ] Device and admin authentication remain enforced.
- [ ] Admin cookie actions remain CSRF-protected.
- [ ] Vision failures fail closed and distinguish unavailable from no-face.
- [ ] Duration remains clamped on both sides.
- [ ] New outbound HTTP has a timeout.
- [ ] Cloud-mirrored telemetry (ThingSpeak) contains no PIN or image bytes.
- [ ] ESP32 static host remains GET-only and serves no admin/image/write route.
- [ ] `firmware/src/web_assets.h` is regenerated after web asset changes.

## Default firmware (demo image)

`firmware/src/testbench_main.cpp` is what `pio run -d firmware` builds: the
menu, keypad, LCD, live protocol mode and lock feedback on the ESP32-S3 N16R8
(`[env:testbench]`, native USB on `/dev/ttyACM0`). Because this is a demo, the
bench flow is the default image; the headless variants are `-e esp32s3` and
`-e esp32doit-devkit-v1`. The firmware must never print a PIN.

- Keypad ribbon: consecutive J1 pins 4–12 = GPIO4/5/6/7/15/16/17/18/8; the row
  wires run bottom-to-top, so logical rows are GPIO8/18/17/16/15.
- Relay GPIO47 is driven **open-drain**: the 5 V module only half-turns on a
  3.3 V high and the coil buzzes. Its `VCC` comes from the external 5 V feed,
  never the board's `5V` pin, and PSU −, relay GND and ESP32 GND are one node.
- Lock feedback (SARY XG-07E yellow/blue) → GPIO11, blue → GND; closed = locked.
- Use `P` (serial) or `A` (keypad) for a 1200 ms lock pulse. Never menu `4`
  with a 500 ms-rated lock.
- Measured on the XG-07E: the bolt retracts ~900 ms after energising and
  re-latches ~1.35 s after release.
- Wiring diagrams: `docs/lock-wiring.html`. Session notes:
  `docs/bench-lock-session.md`.

## Ask before

- Moving PIN authority from the board to Node.
- Adding image/PIN handling to firmware or storing secrets in relay state.
- Reintroducing MQTT or adding a second backend service.
- Making emergency unlock default-on or weakening audit/confirmation.
- Adding accounts, OAuth, multi-box tenancy, or paid cloud dependencies.

Keep changes small and update the plan/runbook when behavior changes.
