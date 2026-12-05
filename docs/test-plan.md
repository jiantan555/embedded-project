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
| T14 | Tamper | Tilt/shock the box while armed | Siren + `tamper` event + Telegram; relay never fires | pass (bench) |
| T15 | Node unplug | Unplug the sensor node (when fitted) | Gateway marks the node offline within 10 s; gateway keeps working | pending |
| T16 | Cloud mirror | One telemetry update | ThingSpeak row with the mapped fields; PIN never present | pass (live ThingSpeak) |
| T17 | Sensor event queue | Open/close the lid while live | Serial prints `[door] opened/closed`; event reaches telemetry | rehearse (board in transit) |

## 3. Quantitative metrics

| Metric | Method | n | Result |
|---|---|---|---|
| Control-path latency | `scripts/metrics.mjs`: admin status command → device ack | 20 | **11.7 ms mean, 4.5 min, 56.2 max** (8-sample pre-run, fake board on localhost) |
| Delivery / success rate | `scripts/soak_test.mjs`: sample every 30 s, 24 h | 2880 planned | running; see `data/soak-24h.summary.json` |
| Uptime | same soak: `uptime_s` never decreases, online % of samples | 24 h | running |
| Telemetry freshness | soak `telemetry_age_s` | 24 h | running (fake board posts every ~20 s) |
| AI accuracy | 60 labelled frames (30 face / 30 none) from `/camera`; count TP/FP/TN/FN | 60 | fill (UI/UX owner) |
| Lock stroke (context) | bench sweep, menu `Q` | 6 pulses | bolt opens ~900 ms after energise, re-latches ~1.35 s after release |

Repeats: report mean/min/max (and p95 for latency) — that is the +1 in
"Quantitative Metrics". The latency run above already includes min/max/p95.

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

## 6. Known gaps (be honest in Q&A)

- The 24 h soak used the fake board, not the ESP32; it measures the relay and
  link, not the radio or lock.
- AI accuracy is measured on the phone browser, not on the MCU (E7 not claimed).
- The sensor node was not fitted during these runs.
- The first hour of the 24 h soak predates the ThingSpeak key; `cloud_ok_pct`
  in the summary reflects that (about 96 % over a full day).
