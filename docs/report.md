# Smart Parcel Box

**Embedded System (CEDT) — Final Project 2026**

Group: _[group name]_ · Members: _[names + student IDs]_
Repository: https://github.com/jiantan555/embedded-project

## Abstract

A parcel box that a courier can open once with a PIN delivered through
Telegram, gated by a fresh face check, and that reports every unlock and
tamper event to the owner. The PIN is generated and verified on the
ESP32-S3 itself; the relay is a transport and audit service and never stores
it. The demo image runs a keypad/LCD menu and a 1 s HTTPS long-poll; the lock
is a 5 V solenoid driven through a relay and clamped to 1–8 s.

## 1. Introduction and problem statement

Online shopping has made the last metre the weak point of delivery. In
Thailand, couriers routinely leave parcels at the lobby, the fence or the
door, and the recipient has no proof of who opened the box or when. A shared
mailroom solves the address problem but not the handover problem: anyone with
lobby access can take a parcel that is not theirs, and the owner only finds out
when the parcel is missing.

The project targets a single household or a small dorm floor: one box, one
owner, many couriers. The owner needs to (1) hand a courier a short-lived,
single-use secret without meeting them, (2) know that the person at the box is
the courier and not a passer-by, and (3) receive evidence when the box is
opened, forced or moved. The courier needs a flow that takes seconds and works
on a phone.

The problem was scoped to a box with a solenoid lock, one ESP32-S3, a phone
camera and a small relay service running on a laptop. _[Replace with the real
problem owner: a dorm mailroom, a family member, or a site visit; the marking
guide rewards a real user and evidence.]_

## 2. Related work

Commercial parcel lockers (Amazon Hub Locker, Parcel Pending) solve the
handover problem by centralising many boxes and issuing a pickup code. They are
shared infrastructure, not a per-home device, and they do not check the face of
the person at the box. Consumer smart locks (Yale, Nuki, August) give the owner
an app and a code, but they are designed for a door and a resident, not for a
one-time courier handover, and they do not combine a delivery PIN with a camera
verdict. Academic IoT parcel-box projects typically add a keypad and a Wi-Fi
notification but keep the PIN in the cloud, which makes the cloud a single point
of compromise.

This project differs in three ways: the **PIN authority is on the board**, the
**AI verdict gates the PIN** rather than replacing it, and the link is a
**long-poll with acknowledgements** so a command is never assumed delivered.
The face model is MediaPipe BlazeFace, a small single-shot detector designed
for mobile inference [1].

## 3. System design

### 3.1 Overview

```
 sensor node (ESP32, planned)      gateway (ESP32-S3)              relay (Node)             dashboard (Next.js)
 ┌──────────────────────┐   UART  ┌──────────────────────┐  HTTPS  ┌──────────────────┐      ┌──────────────┐
 │ DHT22   temp/hum     │ ──────▶ │ LDR, MPU6050         │ ──────▶ │ command queue    │ ───▶ │ owner console│
 │ PIR     motion       │         │ keypad, relay, lock  │ ◀────── │ SQLite, Telegram │      │ device state │
 └──────────────────────┘         │ PIN store (NVS)      │  ack    │ ThingSpeak mirror│      │ events/stats │
                                  └──────────────────────┘         └──────────────────┘      └──────────────┘
                                            ▲                                ▲
                                            │ face verdict (fresh ≤10 s)     │
                                            └──────── phone /camera ─────────┘
```

The sensor node is the second board. It is the part that makes the topology a
real node→gateway→cloud system: two sensor types on the node, two or more on
the gateway. At the time of writing the node board is in transit; the gateway
and cloud paths are complete and measured. _[Update this paragraph when the
node is fitted, with the measured frame rate and delivery rate.]_

### 3.2 Gateway

The ESP32-S3 runs three execution contexts: a sensor task (50 Hz, priority 2)
that owns the LDR, the MPU6050, the siren and the status LEDs; a web task
(priority 1) that serves the static courier page, GET only; and the Arduino
loop, which runs the menu/live state machine and the HTTPS long-poll. The
sensor task starts before Wi-Fi, so the theft alarm does not depend on the
network.

Inputs: LDR on GPIO1 for lid/light, MPU6050 at 0x68 for tilt and shock, a 5×4
keypad, and the lock micro-switch on GPIO11. The lock switch is handled by an
ISR on `CHANGE`; the loop consumes the edge counter, so the bolt cannot re-latch
between two samples without being seen. Outputs: the relay on GPIO47 (open
drain), a buzzer, an RGB PIN LED and a face LED.

The unlock duration is clamped to `[1000, 8000]` ms on both the relay and the
board. The measured XG-07E stroke is about 900 ms to open and 1.35 s to
re-latch, so a 1200 ms pulse is marginal; the demo image uses 1400, 1400 then
1800 ms and skips a retry while the bolt has not re-latched.

### 3.3 Relay and cloud

The relay is a single Node.js process with built-in `http` and `node:sqlite`.
It keeps the command queue, the last telemetry, the event log and the
acknowledgements. A held `GET /api/v1/devices/{id}/commands?wait=N` returns the
moment a command is queued; the board acks with the real duration. Every
command has an id and a TTL, and the board dedupes by id, so a retry cannot fire
the lock twice.

The relay mirrors the latest telemetry to ThingSpeak (raw data, 15 s minimum
interval) and exposes `/healthz` with the cloud result. The PIN is never part of
a telemetry payload: the device route rejects unknown fields before the mirror
is called.

### 3.4 Dashboard and camera

The owner console is Next.js on port 8011, same-origin through `/relay-api`. It
issues and revokes PINs, shows online state, unlock events, failed attempts and
the camera verdict. It never receives the PIN: the PIN travels board → relay →
Telegram in one transient hop.

The camera page runs MediaPipe BlazeFace in the phone browser and posts a
`face_present` verdict every few seconds. The board asks the relay for the
verdict at PIN submit and only accepts one that is present **and** fresh
(10 s window). No page, a stale verdict or a network error all fail closed and
leave the PIN unconsumed.

### 3.5 Message format

```json
GET  /api/v1/devices/{id}/commands?wait=1
→ {"command":{"id":"c_...","type":"verify_pin","payload":{"pin":"******"}}}

POST /api/v1/devices/{id}/ack
← {"command_id":"c_...","status":"ok","result":{"pin_ok":true,"duration_ms":1400}}

POST /api/v1/devices/{id}/telemetry
← {"uptime_s":42,"rssi":-55,"door_open":false,"lock_engaged":true,"pin_active":true,"event":"heartbeat"}
```

The board authenticates with `X-Device-Token`; admin routes use a session or a
bearer token with CSRF on cookie actions. The device link uses TLS with a
pinned root CA when `RELAY_USE_TLS` is on.

### 3.6 PIN and command lifecycles

A PIN is generated on the board, stored as a PBKDF2-HMAC-SHA256 hash in NVS,
and announced once through the relay to Telegram. It is single use, expires,
and locks out after three failures. A command is queued, polled, executed,
acked and recorded; a duplicate id is ignored. An unknown or failed state never
unlocks.

## 4. Implementation notes

- Firmware: PlatformIO, Arduino core, ArduinoJson 6, `LiquidCrystal_I2C`,
  `Keypad`. The default environment is `testbench` (menu + live); the headless
  variants remain behind `-e esp32s3` and `-e esp32doit-devkit-v1`.
- Telemetry when the relay is unreachable is buffered in an 8-entry ring and
  flushed on reconnect; command acks are deliberately not buffered, because a
  command that cannot be acked must fail closed.
- The relay is single-process and single-device by design; scaling to several
  boxes would need per-device state, which is out of scope for the demo.
- The LCD is optional. `initLcd()` probes 0x27 and every draw is gated on
  `lcd_ok`; without the display the menu runs on serial and the courier uses the
  phone terminal. This was the state during the measured runs.

## 5. Test results and performance

The full procedure and the case matrix are in `docs/test-plan.md`.

| Test | Result |
|---|---|
| Safe boot: relay inactive before Wi-Fi | pass |
| Command delivery + ack with real duration | pass |
| PIN issue → Telegram, no PIN in relay/UI | pass |
| Single use, 3-failure lockout, expiry | pass |
| Face fresh → unlock; no/stale face → refuse, PIN not consumed | implemented · rehearsal due |
| Clamp 500 → 1000 ms, 20000 → 8000 ms | implemented on relay + board |
| Relay down → offline, keeps polling, recovers | pass |
| Tamper → siren + event + Telegram | pass |
| Wi-Fi loss → fail closed, queue flush on return | pass (bench) |
| Cloud mirror (mock endpoint) | pass |
| Sensor node unplug | pending (node in transit) |

Quantitative results:

| Metric | Method | Result |
|---|---|---|
| Control-path latency | admin status command → device ack, `scripts/metrics.mjs` | **11.7 ms mean**, 4.5 min, 56.2 max, n=8 (fake board, localhost) |
| 24 h soak | `scripts/soak_test.mjs`, 30 s samples | running; _[fill: success %, online %, uptime resets]_ |
| Telemetry freshness | soak `telemetry_age_s` | _[fill: max age]_ |
| AI accuracy | 60 labelled frames from `/camera` | _[fill: precision / recall]_ |
| Lock stroke | bench sweep, 6 pulses | opens ~900 ms after energise, re-latches ~1.35 s after release |

The control-path number is a lower bound: it includes the relay queue, the
poll, the fake board's handling and the ack, but not the ESP32 radio or the
solenoid. The hardware number will be measured when the board returns.

## 6. Discussion

Against a commercial parcel locker, the box is far cheaper and belongs to the
household, but it has one compartment and no courier network. Against a smart
lock, it adds the one-time PIN, the face gate and the delivery-specific audit
trail. The strongest design choice is the authority split: compromising the
relay does not reveal a usable PIN, and a stale face verdict cannot be replayed.
The weakest points are the single relay process (a laptop is a demo server, not
a service), the missing sensor node at measurement time, and the fact that the
face model runs on the phone rather than on the MCU, so on-device AI (E7) is
not claimed.

Privacy was treated as a constraint: camera frames stay in the browser, only a
boolean verdict is posted, the PIN is never stored outside the board, and the
relay keeps no image bytes. The next step is to fit the node, run the same
metrics on hardware, and replace the laptop relay with a small always-on
gateway.

## 7. Roles, contributions and AI declaration

| Member | Role | Part |
|---|---|---|
| _[name]_ | System Architect & Integration + PM/Test Lead | plan, architecture, test plan, metrics, report |
| _[name]_ | Embedded Developer (Sensor Node) | node firmware, UART, wiring, delivery rate |
| _[name]_ | Embedded Developer (Gateway & Cloud) | firmware, PIN store, protocol, relay, ThingSpeak |
| _[name]_ | UI/UX & Dashboard | dashboard, camera page, courier terminal, alerts |

Each member's notes, file map and verification are in `docs/ownership/`; the
commit history records the split from 5 December 2026.

**AI tools:** the group used AI coding assistants (OpenCode with Claude and
DeepSeek models) for implementation drafts, documentation and test scaffolding.
Every member reviewed and verified their own part and can explain it in Q&A, as
required by §4.6.

## References

1. V. Bazarevsky et al., "BlazeFace: Sub-millisecond Neural Face Detection on
   Mobile GPUs," arXiv:1907.05047, 2019.
2. MediaPipe Face Detector task documentation, Google AI Edge.
3. FreeRTOS reference manual, tasks, queues and semaphores.
4. ESP32-S3 Technical Reference Manual, Espressif Systems.
5. Amazon Hub Locker and Parcel Pending product documentation (comparison).
6. OWASP Application Security Verification Standard, authentication and
   transport chapters (design reference).
