# 03 — Embedded Developer (Gateway & Cloud)

**Owner:** jiantan555  **GitHub:** `jiantan555`  **Committed:** _fill date_
You own the ESP32-S3 gateway firmware and the Node relay: command queue, PIN
verification, face gate, actuation, telemetry, TLS, Telegram and cloud upload.

## In my own words (5–8 sentences, write this yourself)

_TODO: what the gateway does, what it refuses to do, and where state lives._

## What I own

- `firmware/src/testbench_main.cpp` — demo image (default build)
- `firmware/src/main.cpp` — headless image
- `firmware/src/protocol.*` — long-poll, dispatch, ack, dedupe, actuation
- `firmware/src/pin_store.*` — PBKDF2 hash, single use, lockout, expiry
- `firmware/src/sensors.*` — LDR, MPU6050, alarm, LEDs, sensor task
- `firmware/src/web_server.*` — GET-only static terminal
- `server/index.mjs` — device API, admin API, queue, Telegram, SQLite
- Cloud upload (ThingSpeak) — to be added

## What I must be able to point at

- `server/index.mjs` — `deviceAuth()`, `/commands`, `/ack`, `/telemetry`, `/face`
- `firmware/src/protocol.cpp` — `tick()`, `dispatch()`, `actuate()`, `setPollWait()`
- `firmware/include/config.h` — clamp bounds, `POLL_WAIT_S`, TTL
- The ack body: `command_id`, `status`, real duration
- The board's dedupe of command ids

## Questions I will be asked (prepare a 30-second answer each)

1. Walk the unlock path from command to bolt, including the fresh-face gate.
2. Where is the duration clamped, and why on both relay and board?
3. What exactly does the ack carry, and what happens on a duplicate command?
4. How is the PIN verified? Hash, salt, single use, lockout, expiry.
5. How does the board prove it is the board, and how is the relay's certificate pinned?
6. What happens if the relay returns 500, times out, or restarts mid-command?
7. Why a 1 s poll in the demo and 20 s in the headless image? What does the poll block?
8. How does telemetry reach the dashboard and the cloud, and what fields are allowed?
9. Why no MQTT? What does the board do while Wi-Fi is down?
10. What may the ESP32 static web server serve, and what may it never serve?
11. Show the clamp test (request 500 ms and 20000 ms) and the ack values.
12. Where would a PIN leak, and what prevents it?

## Verification I ran (paste the command and the output)

- [ ] Issue a PIN → Telegram receives it → dashboard shows no PIN
- [ ] Unlock with a fresh face → ack duration inside 1000–8000 ms
- [ ] Unlock with no/stale face → refusal, PIN not consumed
- [ ] Stop the relay → dashboard offline, board keeps polling, restart recovers
- [ ] ThingSpeak row for a telemetry update
- [ ] `curl` the health endpoint and one telemetry read

## If it breaks in the demo, I say

_TODO: fake board fallback, headless image, serial log, last ack in SQLite._

## Commit checklist

- [ ] name + GitHub handle at the top
- [ ] answers in my own words
- [ ] clamp/ack/ThingSpeak evidence pasted
- [ ] only this file staged (`git add docs/ownership/03-gateway-cloud.md`)
