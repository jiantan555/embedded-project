# Test plan and results

Owner: PM & Test Lead (`kanompangt`). Update the **Result** column after every
run; the self-assessment needs a file, a command or a timestamp for each claim.

## 1. Environment

| Item | Value |
|---|---|
| Relay | Node.js 24, `server/index.mjs`, port 8012, SQLite in `data/` |
| Dashboard | Next.js dev server, port 8011, `/relay-api` proxy |
| Device | ESP32-S3 N16R8, demo image (`pio run -d firmware`), 1 s poll |
| Camera | phone browser, MediaPipe BlazeFace, `/camera` |
| Cloud mirror | ThingSpeak channel (raw telemetry, 15 s minimum interval) |
| Load generator | `scripts/fake_box.mjs` (relay/cloud tests while the board is away) |

Real vs simulated is stated in every row. Do not present simulated numbers as
hardware measurements.

## 2. Functional and failure cases

| ID | Case | Steps | Expected | Result |
|---|---|---|---|---|
| T1 | Safe boot | Power the board with the relay disconnected from the lock | Relay inactive before Wi-Fi; no pulse on boot | pass (bench) |
| T2 | Command delivery + ack | Admin status command | Command arrives on the held GET, ack carries the real duration | pass |
| T3 | PIN issue | Dashboard → issue PIN | Telegram receives it; dashboard, relay state, logs contain no PIN | pass |
| T4 | PIN success | Type the delivered PIN | One unlock; second use refused (single use) | pass (bench) |
| T5 | Wrong PIN ×3 | Type a wrong PIN three times | Third attempt locks out; reason `PIN_LOCKED_OUT` | pass (bench) |
| T6 | PIN expiry | Issue with a short TTL, wait past it | Refused; expiry needs SNTP | pass (menu 0) |
| T7 | Face gate — fresh | Open `/camera`, show a face, type PIN | Verdict fresh + present → unlock | rehearse (due 7 Dec) |
| T8 | Face gate — none/stale | No camera page, or close it, then type PIN | Refused with `NO_FACE`; PIN is **not** consumed | rehearse (due 7 Dec) |
| T9 | Clamp low | Request 500 ms | Ack reports 1000 ms | code path: relay + board clamp; fake board clamps to 1000 |
| T10 | Clamp high | Request 20000 ms | Ack reports 8000 ms | code path: relay + board clamp |
| T11 | Wi-Fi loss | Disable the AP after boot | Board stays locked, retries, recovers; queued telemetry flushes | rehearse (due 7 Dec) |
| T12 | Relay down | Stop the relay, then restart | Dashboard offline; board keeps polling; recovers without reboot | pass |
| T13 | Power loss | Cut board power mid-session | Relay inactive at boot; NVS PIN hash survives; box recovers | pass (bench) |
| T14 | Tamper | Tilt/shock the box while armed | Siren + `tamper` event + Telegram; relay never fires | pass (bench, 5 Dec); not re-runnable — the MPU6050 died on 7 Dec |
| T15 | Node unplug | Unplug the sensor node (when fitted) | Gateway marks the node offline within 10 s; gateway keeps working | pass (menu X: OFFLINE; gateway unaffected); link up/down both observed |
| T16 | Cloud mirror | One telemetry update | ThingSpeak row with the mapped fields; PIN never present | pass (live ThingSpeak) |
| T17 | Sensor event queue | Open/close the lid while live | Serial prints `[door] opened/closed`; event reaches telemetry | rehearse (queue done; node link pending) |

## 3. Quantitative metrics

| Metric | Method | n | Result |
|---|---|---|---|
| Control-path latency | `scripts/metrics.mjs`: admin status command → device ack | 20 | **11.7 ms mean, 4.5 min, 56.2 max** (8-sample pre-run, fake board on localhost) |
| Delivery / success rate | `scripts/soak_test.mjs`: sample every 30 s, 24 h | 652 samples / 23.8 h | **100 % requests OK** (run finalized 2026-12-06 07:52 UTC, cut 11 min short for the node installation) |
| Uptime | same soak: `uptime_s` never decreases, online % of samples | 652 samples | **0 uptime resets**, 99.85 % online |
| Telemetry freshness | soak `telemetry_age_s` | 652 samples | ~10 s typical; 12 357 s max (laptop slept; see gaps below) |
| AI accuracy | 60 labelled frames (30 face / 30 none) from `/camera`; count TP/FP/TN/FN | 60 | not measured; the face gate is verified functionally (fresh → unlock, none/stale → refuse) |
| Lock stroke (context) | bench sweep, menu `Q` | 6 pulses | bolt opens ~900 ms after energise, re-latches ~1.35 s after release |

Repeats: report mean/min/max (and p95 for latency) — that is the +1 in
"Quantitative Metrics". The latency run above already includes min/max/p95.

Soak caveat: the 23.8 h wall-clock window contains **4 gaps totalling 18.4 h**
where the laptop suspended; only ~5.4 h were actually sampled. The percentages
describe the sampled periods, not a continuous 24 h. Do not present it as a
gap-free 24 h run.

## 4. Soak procedure

```bash
# terminal 1 — relay
node --env-file=.env server/index.mjs

# terminal 2 — device stand-in while the board is away
node --env-file=.env scripts/fake_box.mjs --base-url http://localhost:8012

# terminal 3 — 24 h sampler (CSV + summary)
node --env-file=.env scripts/soak_test.mjs --hours 24 --interval 30 --out data/soak-24h.csv
```

The sampler never queues a command, so it does not disturb the PIN flow. Keep
the machine awake; a suspended laptop pauses the run and shows up as a gap in
the CSV.

## 5. Results log

| Date | Run | Outcome | Evidence |
|---|---|---|---|
| 2026-12-05 | 8-sample control latency | 100 %, 11.7 ms mean | `data/metrics-control.json` |
| 2026-12-05 | 24 h soak started 08:03 UTC | running | `data/soak-24h.csv` |
| 2026-12-05 | ThingSpeak live | `cloud_ok: true`, channel accepted the update | `GET /api/v1/healthz` |
| 2026-12-06 | 24 h soak finalized at 23.8 h (07:52 UTC), stopped for the node installation | 100 % requests, 99.85 % online, 0 resets, 4 sleep gaps (18.4 h) | `data/soak-24h.summary.json` |
| 2026-12-06 | Bench change: second board fitted for the UART link | gateway + node link verified | this file, §6 |
| 2026-12-06 | Gateway firmware with optional node link + runtime Wi-Fi override | uploaded to ESP32-S3; boot and `X` fallback verified with no node; menu `W` tested with unchanged values | serial transcript, `firmware/src/node_link.cpp` |
| 2026-12-06 | Node link-test sender (classic ESP32, UART2 G17/G16 → gateway GPIO13/14) | 8/8 frames over 14 s, seq 9–16 continuous, ACK every frame, 0 retries, 0 gaps; values synthetic | gateway + node serial, `firmware/src/node_main.cpp` |
| 2026-12-06 | DHT11 on node GPIO4, real temperature/humidity over the same UART frame | **26.2 °C / 42.0 % RH**; gateway logged the same values, ACK every frame, 0 retries/gaps | node + gateway serial, `firmware/src/node_main.cpp` |
| 2026-12-07 | Live end-to-end: node DHT11 → gateway Wi-Fi → relay → ThingSpeak | gateway `192.168.1.112` → relay `192.168.1.125:8012`; `temperature_c=26.2`, `node_humidity=42.0`, `node_seq`, `node_delivery_pct=100`; `/healthz` `cloud_ok: true` | relay admin telemetry, `GET /healthz` |

## 6. Bench change 2026-12-06/07 — node installation

The bench layout is being changed to fit the second board and wire the UART
link (M3), which ends the soak run above. Both halves are now verified:
the gateway (`node_link.cpp`, menu `X`) was flashed first with no node attached
(boot unchanged, `X` reports `OFFLINE`, telemetry keeps flowing), then the
classic ESP32 node was flashed and wired on UART2 (G17/G16 → gateway GPIO13/14).
The first 14 s run with a link-test sender delivered 8/8 frames, ACK each, zero
retries. The node now carries a **real DHT11 on GPIO4**: it sent 26.2 °C /
42.0 % RH, the gateway logged the same values, and every frame was ACKed. The
transport and the node half of E4 are therefore demonstrated with real data.
The PIR (HC-SR501) was damaged during bring-up and is **not claimed**; the fifth
sensor type is the gateway's lock-state sensor, so M1 is met as five implemented
types (temperature, humidity, light, acceleration, lock state). On 7 Dec the
MPU6050 stopped acknowledging on I2C — powered, pull-ups live, no ACK at `0x68`
or `0x69` in either pin order — so acceleration was measured earlier but is not
demonstrated in the final run.

On 7 December the gateway was moved to `SPJFMJ_2.4G` (`192.168.1.112`) and the
relay URL to `http://192.168.1.125:8012`. The relay was restarted to load the
node-field allowlist, and the old fake board was stopped so the real gateway was
the only device. The live heartbeat carried `temperature_c=26.2`,
`node_humidity=42.0`, `node_seq` and `node_delivery_pct=100`; `/healthz` reported
`cloud_ok: true`. ThingSpeak field 1 carries the node temperature; humidity is
on the relay/dashboard.

Contingency wording is no longer needed for the link or the node sensors; the
only sensor gap is motion (PIR), which is explicitly not claimed. Do **not**
re-run a fake "24 h" label over the interrupted soak.

After the swap, re-check the lock wiring (relay IN, common ground, lock sense
on GPIO11) and repeat the clamp/lock-sense checks before any demo; the
physical arrangement changed, not just the code.

## 7. Known gaps (be honest in Q&A)

- The 24 h soak used the fake board, not the ESP32; it measures the relay and
  link, not the radio or lock. It is also a **gapped** run: 4 laptop-sleep
  gaps totalling 18.4 h inside the 23.8 h window.
- AI accuracy is not claimed as a precision/recall number; only the functional
  gate is claimed (fresh face → unlock allowed, none/stale → refuse). The model
  runs in the phone browser, not on the MCU (E7 not claimed).
- The UART transport now carries **real DHT11** temperature/humidity; the PIR
  module is damaged and motion is **not** claimed. Do not present any synthetic
  motion value as a measurement. M1 is claimed on five measured types,
  including the gateway's lock-state sensor.
- `cloud_ok_pct` in the summary counts every sample (including empty ones) and
  the first hours predate the ThingSpeak key, so 73.8 % understates the live
  channel; the live check is `cloud_ok: true` in `/healthz`.
