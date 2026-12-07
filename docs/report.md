# Smart Parcel Box

**Embedded System (CEDT) — Final Project 2026**

Group: cvmy · Repository: https://github.com/jiantan555/embedded-project

Members: Theerith Tantirodchanamate (6833126921), Pongpanot Chantana (6833171021), Tanapong Sirirattanapanya (6833108621), Sirawit Kanchanakhirithamrong (6833266021)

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

The problem was scoped to a box with a solenoid lock, one ESP32-S3 gateway, a
second ESP32 sensor node, a phone camera and a small relay service running on a
laptop. The target user is a household or a small dorm floor where the owner
cannot meet every courier; the demo uses the bench as the site visit and
measures the same flow end to end.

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

![Figure 1 — System architecture: sensor node → gateway → relay → dashboard, with the phone camera posting a face verdict to the relay.](architecture.png)

The sensor node is the second board. It is the part that makes the topology a
real node→gateway→cloud system: two sensor types on the node, three on the
gateway. The node carries a DHT11 on GPIO4, so temperature and humidity are
real measurements; the gateway carries the LDR (light), the MPU6050
(acceleration) and the lock-state sensor — five sensor types in total, two on
the node and three on the gateway. During the final test on 7 Dec the MPU6050
stopped acknowledging on I2C: it is powered and its bus pull-ups are live, but
it NACKs at `0x68`, at `0x69` and across the whole `0x08–0x77` range, and stays
silent with SDA/SCL reversed. Acceleration is therefore **implemented but not
demonstrated in the final run**; the other four types were measured live. The
UART link is verified end to end with an ACK on every frame. The HC-SR501 PIR
was damaged during bring-up (reverse power) and is **not claimed**. The gateway
and cloud paths are complete and measured.

### 3.2 Gateway

The ESP32-S3 runs three execution contexts: a sensor task (50 Hz, priority 2)
that owns the LDR, the MPU6050, the siren and the status LEDs; a web task
(priority 1) that serves the static courier page, GET only; and the Arduino
loop, which runs the menu/live state machine and the HTTPS long-poll. The
sensor task starts before Wi-Fi, so the theft alarm does not depend on the
network.

Inputs: LDR on GPIO1 for lid/light, MPU6050 at 0x68 for tilt and shock (the
module failed during the final test; see §3.1), a 5×4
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

On 7 December 2026 the gateway was moved to the working 2.4 GHz network
(`SPJFMJ_2.4G`, address `192.168.1.112`) and the relay URL was set to
`http://192.168.1.125:8012`. A live heartbeat then carried the real node fields:
`temperature_c = 26.2`, `node_humidity = 42`, `node_seq`, `node_online = true`
and `node_delivery_pct = 100`; `/healthz` returned `cloud_ok: true`. ThingSpeak
field 1 carries the node temperature; the humidity is visible on the relay and
the dashboard. No PIN or image material is in that path.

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

### 3.7 Hardware and wiring

The gateway is the only board connected to the lock; the sensor node shares
only UART and ground. There is exactly one ground node: PSU −, relay GND,
gateway GND and node GND. The lock and the relay coil are powered from the
external 5 V PSU, never from the board's `5V` pin.

**Gateway pin map (ESP32-S3 N16R8, default `testbench` image)**

| Signal | Pin | Wiring / note |
|---|---|---|
| Relay driver `IN` | GPIO47 | 5 V `SRD-05VDC-SL-C` module; VCC = PSU +5 V, GND = common; GPIO is **open-drain** and active low |
| Lock feedback | GPIO11 | SARY XG-07E yellow; blue → PSU −; ISR on `CHANGE`; closed = locked; dry contact, never 5 V into it |
| Lid / light | GPIO1 | LDR to 3V3, internal pull-up; analog lid state |
| IMU | GPIO9 / GPIO10 | I2C SDA / SCL; MPU6050 at `0x68` (module failed on 7 Dec; no ACK) |
| Keypad | rows GPIO8/18/17/16/15, cols GPIO4/5/6/7 | ribbon J1 pins 4–12 = GPIO4/5/6/7/15/16/17/18/8; row wires run bottom-to-top |
| Buzzer | GPIO12 | active buzzer |
| RGB / face LED | GPIO38/39/40 and GPIO41 | status colours and face-gate indicator |
| Node UART1 | RX GPIO13, TX GPIO14 | 115200 8N1, J1 pins 19/20 |
| USB | native USB-JTAG | `/dev/ttyACM0`; 5 V input |

**Node pin map (classic ESP32 DevKit V1, `env:node`)**

| Signal | Pin | Wiring |
|---|---|---|
| DHT11 `DATA` | GPIO4 | VCC → 3V3, GND → GND; 10 kΩ pull-up to 3V3 if the sensor is bare |
| PIR `OUT` | GPIO27 | VCC → VIN/5 V, GND → GND; current HC-SR501 is damaged and not fitted |
| UART2 `TX` | GPIO17 | → gateway GPIO13 (RX1) |
| UART2 `RX` | GPIO16 | ← gateway GPIO14 (TX1) |
| Ground | GND | common with gateway and PSU − |
| Onboard LED | GPIO2 | frame/status indicator |

**Power and lock path**

```text
PSU +5V ──┬── relay VCC
          └── lock red
PSU −    ──┬── relay GND (control side)
           ├── ESP32 GND
           └── relay NO
relay COM ── lock black
relay IN  ── GPIO47 (open-drain)
lock yellow ── GPIO11 (feedback, closed = locked)
lock blue   ── PSU −
1N4007 across red/black, band to +5 V
```

The relay contact is a dry switch in the lock's low side: the coil always sees
+5 V, and the relay connects the other end to 0 V. `COM` + `NO` are used so a
power loss leaves the box locked. The 1N4007 clamps the solenoid's flyback.

**UART cross-connect**

```text
node G17 (TX2) → gateway GPIO13 (RX1)
node G16 (RX2) ← gateway GPIO14 (TX1)
node GND       ↔ gateway GND
115200 8N1
```

**Timing, protocol and network**

- Node frame every 2 s: `N,<seq>,<temp>,<hum>,<motion>,<crc8>`; CRC-8/ATM
  (poly `0x07`) over the body before the final comma; ACK
  `A,<seq>,<crc8>`; 400 ms ACK timeout; up to 3 sends; gateway dedupes by
  `seq` and marks the node offline after 10 s.
- Gateway long-poll: 1 s window in the demo image, 20 s in the headless image;
  every command has an id, a 60 s TTL, an ack and board-side dedupe.
- Telemetry: 8-entry ring while the relay is unreachable; live heartbeat every
  60 s; ThingSpeak update floor 15 s.
- Network: gateway `192.168.1.112` on `SPJFMJ_2.4G` (2.4 GHz only); relay
  `http://192.168.1.125:8012`; frontend `http://192.168.1.125:8011`; the runtime
  override is stored in NVS (`W`) and falls back to `secrets.h` (`Z`).

**Bench safety note.** The XG-07E label rates 500 ms energise, while the
measured bolt needs about 900 ms to retract and 1.35 s to re-latch. The demo
therefore uses 1400 ms and accepts the over-label risk on the bench; a
production unit would use a lock rated for the longer pulse. The firmware still
clamps every request to `[1000, 8000]` ms on both relay and board, and fails
closed on any unknown state.

## 4. Implementation notes

- Firmware: PlatformIO, Arduino core, ArduinoJson 6, `LiquidCrystal_I2C`,
  `Keypad`. The default environment is `testbench` (menu + live); the headless
  variants remain behind `-e esp32s3` and `-e esp32doit-devkit-v1`.
- Cross-task events: the sensor task owns the lid/tamper state and posts
  door/tamper/alarm events on an 8-entry FreeRTOS queue; the Arduino loop
  consumes them. Priorities: sensors 2, web 1, loop 1; the shared I2C bus is
  protected by a mutex.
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
| Cloud mirror (live ThingSpeak) | pass |
| Sensor node unplug | pass (gateway marks link down/up, keeps working; ACK resumes) |

Quantitative results:

| Metric | Method | Result |
|---|---|---|
| Control-path latency | admin status command → device ack, `scripts/metrics.mjs` | **11.7 ms mean**, 4.5 min, 56.2 max, n=8 (fake board, localhost) |
| 24 h soak | `scripts/soak_test.mjs`, 30 s samples | **652 samples over 23.8 h**: 100 % requests, 99.85 % online, 0 uptime resets; ended 11 min early for the node installation |
| Soak gaps | same CSV, inter-sample intervals | 4 laptop-sleep gaps totalling 18.4 h; the percentages cover the sampled periods, not a continuous 24 h |
| Telemetry freshness | soak `telemetry_age_s` | ~10 s typical; 12 357 s max, measured across a sleep gap |
| Face gate (functional) | `/camera` fresh, absent and stale cases | fresh → unlock allowed; none/stale → refused, PIN not consumed. No precision/recall claim |
| Lock stroke | bench sweep, 6 pulses | opens ~900 ms after energise, re-latches ~1.35 s after release |
| Node UART link + DHT11 (bench) | DHT11 on GPIO4 → gateway, one frame every 2 s | **26.2 °C / 42.0 % RH**, ACK on every frame, 0 retries, 0 gaps over the bench run; PIR damaged and not claimed |
| Live end-to-end (7 Dec) | node DHT11 → gateway Wi-Fi → relay → ThingSpeak | **26.2 °C / 42 % RH**, `node_online`, `node_seq`, `node_delivery_pct = 100`; gateway `192.168.1.112` → relay `192.168.1.125:8012`; `/healthz` `cloud_ok: true` |

The control-path number is a lower bound: it includes the relay queue, the
poll, the fake board's handling and the ack, but not the ESP32 radio or the
solenoid. The hardware number will be measured when the board returns.

The soak window is 23.8 h of wall clock, not a clean 24 h: the laptop
suspended four times and only ~5.4 h were actually sampled. It is reported as
an interrupted run, and the run was stopped deliberately on 6 December when
the bench was rearranged to fit the sensor node.

## 6. Discussion

Against a commercial parcel locker, the box is far cheaper and belongs to the
household, but it has one compartment and no courier network. Against a smart
lock, it adds the one-time PIN, the face gate and the delivery-specific audit
trail. The strongest design choice is the authority split: compromising the
relay does not reveal a usable PIN, and a stale face verdict cannot be replayed.
The weakest points are the single relay process (a laptop is a demo server, not
a service), the damaged PIR (so motion is not claimed and the fifth sensor type
is the gateway's lock-state sensor), and the fact that the face model runs on the
phone rather than on the MCU, so on-device AI (E7) is not claimed.

Privacy was treated as a constraint: camera frames stay in the browser, only a
boolean verdict is posted, the PIN is never stored outside the board, and the
relay keeps no image bytes. The next step is to replace the PIR when a spare is
available, run the same metrics on hardware, and move the laptop relay to a
small always-on gateway.

### 6.1 Bench change and contingency (6–7 December 2026)

The bench was rearranged on 6 December to fit the second board and wire the
UART link, which ended the soak run at 23.8 h. The link was verified first with
a link-test sender (8/8 frames, ACK each, 0 retries) and then with the real
DHT11: the node sent 26.2 °C / 42.0 % RH frames, the gateway logged the same
values, and every frame was acknowledged. The transport and the node half of E4
are therefore demonstrated with real data. The PIR was damaged during bring-up
and is not claimed; the fifth sensor type is the gateway's lock-state sensor.
After the swap the lock wiring and the clamp/lock-sense checks are repeated,
because the physical arrangement changed as well as the code.

On 7 December the gateway was moved to the working network (`SPJFMJ_2.4G`,
`192.168.1.112`) and the relay URL was set to `http://192.168.1.125:8012`. The
relay process was restarted so the node-field allowlist was loaded, and the old
fake board was stopped so the real gateway was the only device. A live heartbeat
then contained the real node values and `/healthz` reported `cloud_ok: true`;
the full node → gateway → relay → ThingSpeak path is now the one used for the
demo.

## 7. Roles, contributions and AI declaration

| Member | Role | Part |
|---|---|---|
| Theerith Tantirodchanamate (6833126921) | System Architect & Integration + PM/Test Lead | plan, architecture, test plan, metrics, report |
| Tanapong Sirirattanapanya (6833108621) | Embedded Developer (Sensor Node) | node firmware, UART, wiring, delivery rate |
| Sirawit Kanchanakhirithamrong (6833266021) | Embedded Developer (Gateway & Cloud) | firmware, PIN store, protocol, relay, ThingSpeak |
| Pongpanot Chantana (6833171021) | UI/UX & Dashboard | dashboard, camera page, courier terminal, alerts |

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
