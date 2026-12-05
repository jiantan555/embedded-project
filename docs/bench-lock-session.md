# Bench session — relay + XG-07E lock

Record of the bench bring-up of the relay channel and the lock on the
ESP32-S3 demo image (`[env:testbench]`, now the default build). Problems, what
was tried, what fixed it, and what is still open.

- **Board:** ESP32-S3 N16R8, `[env:testbench]` (default build), native USB (`303a:1001`) on
  `/dev/ttyACM0`.
- **Relay:** 5 V module, `SRD-05VDC-SL-C` contacts (10 A 250 VAC / 10 A
  30 VDC), active-low input, 3 control pins + 3 screw terminals.
- **Lock:** SARY XG-07E, 5 V, 0.8 A rated (label 1.5 A), max 500 ms energise,
  four wires: red/black coil, yellow/blue micro-switch.
- **Final wiring:** see `docs/lock-wiring.html`.

## 1. Problems and solutions

| # | Symptom | Cause | Fix |
|---|---|---|---|
| 1 | Two lock wires "blue and yellow" treated as data | They are one pair of four; the lock has a coil pair and a switch pair | Identified by continuity and the model number: red/black = coil, yellow/blue = micro-switch |
| 2 | Relay never clicked | `VCC` was taken from the board's `5V` pin, which is an **input** on this board | Fed `VCC` from the external 5 V supply |
| 3 | Relay clicked on one supply but not another | No **common ground** between the isolated charger and the ESP32 | Tied PSU −, relay GND and ESP32 GND into one node |
| 4 | Serial showed only `ESP-ROM:…` and then nothing | Cable in the board's **UART** socket; the app's `Serial` goes out the **native USB** socket | Moved the cable to the USB socket (`303a:1001`) |
| 5 | Relay buzzed loudly at idle | 3.3 V GPIO into a 5 V-logic opto input: partially on, coil chatters | Relay pin driven **open-drain**; the module's pull-up then holds `IN` at 5 V |
| 6 | 400/500 ms pulse produced no movement | The shape-memory actuator needs ~900 ms | Bench pulse raised to **1200 ms** |
| 7 | Feedback read `OPEN` even when the lock was latched | The switch follows the bolt and the re-latch takes ~1.35 s | Read the switch only after the mechanism settles |
| 8 | Lock "stayed in" after a pulse | Observed re-latch delay; not reproduced as an electrical fault | Monitor with `B`; see open issue 2 |

## 2. Struggle — dead ends and how each was found

Constraints: no multimeter for most of the session, one USB-C port on the
laptop, and only the board, relay, lock and keypad on the bench.

Dead ends worth recording:

- **Thought the module was active-high.** A boot click and a lock that stayed
  unlocked suggested it. Hard-wiring `IN` to `GND` and to `5 V` showed the
  opposite: `GND` energises, `5 V` releases.
- **Thought the feedback switch was a strike/door sensor.** It reads `OPEN`
  whenever the bolt is out, which looked like "door not closed". The 1200 ms
  trace settled it: the switch follows the bolt (`LOCKED` when seated, `OPEN`
  while retracted).
- **Thought the relay was stuck on** after a pulse. The next clean run showed
  `level=1` on release and a re-latch 1.35 s later — it was the return delay,
  not a stuck driver.
- **Blamed the charger for noise.** Repeating the run gave an identical,
  orderly trace, so the supply was not corrupting the result.

How each fault was localised:

- **Lock wiring:** four wires, two pairs. The model number and the manual
  (`XG07E`, "power on to open, power off to close", built-in micro-switch)
  settled which pair was which.
- **Relay pins:** the block is silkscreened **常开 (NO) · 公共端 (COM) ·
  常闭 (NC)**, left to right. Confirmed with continuity: COM–NC closed at
  rest, COM–NO closed when energised.
- **No click:** compared what the module needs (`VCC` + `GND` + `IN`) against
  what it had. The supply was present, so the next suspect was the `5V` pin —
  which turned out to be an input.
- **Buzz:** reproduced with `IN` hard-wired: floating → quiet, `GND` → click,
  `5 V` → click. Only the 3.3 V GPIO state buzzed — the signature of a
  half-driven opto input.
- **Duration:** a one-shot 1000 ms pulse actuated the bolt; 500 ms did not.
  That also proved the contact path and the coil were fine.

## 3. Measurements (bench, 5 V rail)

| Event | Time from test start |
|---|---|
| Relay closes (GPIO47 → 0) | ~450 ms |
| Feedback switch opens (bolt retracted) | ~1350 ms — **~900 ms after energising** |
| Relay opens (GPIO47 released) | ~1650 ms (1200 ms pulse) |
| Feedback switch closes again (re-latched) | ~2800 ms — **~1350 ms after release** |

Derived: the lock needs ~900 ms of power to move, and stays unlocked for about
2.3 s per open (1200 ms pulse + 1.35 s return).

## 4. Final wiring

```
PSU +5V ──┬── relay VCC
          └── lock red
PSU −    ──┬── relay GND (control side)
           ├── ESP32 GND
           └── relay NO

relay COM ── lock black
relay IN  ── GPIO47 (open-drain)
lock yellow ── GPIO11 (feedback, closed = locked)
lock blue   ── PSU − (same node as ESP32 GND)
1N4007 across red/black, band to +5 V
```

Rules that came out of this session:

- `VCC` is the relay coil's power, not a signal. `IN` only instructs the driver.
- The contact side (`COM`/`NO`/`NC`) has no ground; it is a dry switch.
- There is exactly one ground node: ESP32 GND = relay GND = PSU −.
- Never take the lock's 1.5 A from the board.

## 5. Testbench changes

Added to `firmware/src/testbench_main.cpp`:

| Key | Action |
|---|---|
| `P` (serial) / `A` (keypad) | Pulses 1400, 1400, then 1800 ms with a sense trace; stops at the first attempt that moves the bolt |
| `Q` (serial) | Pulse sweep 1000–2500 ms; prints the exact open time for each step |
| `N` (serial or keypad) | Type a PIN; a verified PIN now unlocks using the same traced pulse |
| `B` (serial) | Live feedback monitor, prints every state change |
| `4` | Unchanged, but **must not be used with a 500 ms-rated lock** (1 s and 2 s holds) |

Other changes:

- `TB_LOCK_SENSE` = GPIO11, `INPUT_PULLUP`, closed = `LOCKED`.
- Relay pin is `OUTPUT_OPEN_DRAIN`; `relayWrite(true)` pulls low and
  `relayWrite(false)` releases the pin.
- `docs/lock-wiring.html` — wiring page with the ground clarification.
- Runbook and `AGENTS.md` updated with the bench wiring, the supply rule and
  the measured timings.

## 6. Decisions

**Taken**

1. Bench pulses are **1400, 1400, then 1800 ms**; menu `4` is forbidden while the lock is wired.
2. The relay is driven **open-drain** in the demo image.
3. Lock feedback is **demo-only** (GPIO11); the headless image keeps no lock
   sensor, so `main.cpp` and the plan are untouched.
4. `VCC` comes from the external 5 V feed, never the board's `5V` pin.
5. The power bank / a 2 A supply is the bench source; a USB-C charger with a
   cut cable gives 0 V without a CC pull-down, and a laptop port is too weak.

**Open**

1. **Clamp versus lock rating.** The plan clamps unlock to 1000–8000 ms, but
   this lock is rated 500 ms and needs ~900 ms in practice. Options: accept the
   over-rating and keep opens rare, or use a continuous-duty strike. Changing
   the clamp minimum is a plan change and needs a human decision.
2. **Return reliability.** One run left the lock open and it did not re-latch
   within the window; another run re-latched at ~1.35 s. A fail-secure lock
   that sometimes stays open is a demo safety risk and needs a repeat test.
3. **Driver cleanliness.** Open-drain works here, but the module's input
   behaviour between 3.3 V and 5 V is marginal. A proper 3.3 V-compatible
   module, an NPN driver, or a Schottky + pull-up would remove the doubt.

## 7. Next steps

- Repeat the open/re-latch cycle 10× and record how often it fails to re-latch.
- Decide open issue 1 before the demo; update `smart_parcel_box_plan_v2.md` in
  the same change if the clamp or the lock assumption changes.
- If the module is kept: fit the driver (NPN or Schottky + 10 kΩ) so the ESP32
  never sources current into a 5 V input.
- Run the keypad monitor (`2`) once the port is on the native USB socket, and
  re-check the LCD (`1`) when it is wired.

## 8. 2026-11-30 — PIN unlock end to end, pulse fallback

Demo image `0f6e85e`. LCD still not wired, so every result below is read from
the serial console; the PIN is never printed.

### 8.1 What was verified

| Step | Evidence |
|---|---|
| Relay issues a PIN | `[pin] issued (telegram=ok)` |
| Telegram delivery | a new 6-digit PIN arrived on the phone |
| Keypad entry and local verify | `[pin] verify -> ok=1 locked=0 left=3` |
| Unlock | `[lock] t=0 relay ON` → `sense=OPEN` |
| Single use | same PIN again → `ok=0`, `left=0`, no `[lock]` lines |

So the full chain works: relay → board → Telegram → keypad → verify → relay
contact → bolt. The keypad path had no actuation at all before this session.

### 8.2 Lock timing (wall charger, 5 V, 1200 ms pulse)

| Run | Bolt opens (after energise) | Re-latch (after release) |
|---|---|---|
| Sweep 1000 ms, power bank | 1160 ms | never, 6 s window |
| `P`, wall charger | 1050 ms | 2000 ms |
| `P`, PIN-unlock run | 1250 ms — **after** release | never, 2.35 s window |
| `P`, final | 1190 ms | still open at end of trace |

The threshold is 1190–1250 ms, so a 1200 ms pulse is a coin flip: about half of
the unlocks only finish the stroke after power is removed. The bench pulse is
now 1400 ms with an **1800 ms retry**, and the retry is skipped while the bolt
has not re-latched.

### 8.3 Relay traps that cost the most time

| Symptom | Cause | Rule |
|---|---|---|
| Admin `issue-pin` returned `BOX_OFFLINE`, yet a new PIN still arrived | `enqueueAndWait` gives up after 15 s; the command stays queued and later executes | never retry blindly — check Telegram and the `commands` table |
| Three `issue_pin` rows queued | six retries, each enqueued before it timed out | each issue overwrites the PIN; only the newest message works |
| Board never rejoined Wi-Fi | deauth `reason=201/202` leaves a stale PMK | live mode now resets the radio like the headless image |
| Ack never recorded | the board left live mode (`S`) right after the command | stop live mode only after the ack |

Clearing the queue has to happen with the relay stopped — `persistSoon()`
rewrites `commands` from memory:

```
kill <relay pid>
sqlite3 data/node-relay.sqlite "delete from commands; pragma wal_checkpoint(TRUNCATE);"
node --env-file=../.env index.mjs
```

This needs a real fix in `server/index.mjs`: return a distinct "queued, no ack"
state instead of `BOX_OFFLINE`, and dedupe `issue_pin` so one admin action is
one PIN and one Telegram message.

### 8.4 Network facts

- **ChulaWiFi is WPA-EAP** (802.1X). `WiFi.begin(ssid, pass)` cannot join it, so
  the board has no usable campus network.
- Working setup: phone hotspot `TheA52`, laptop `10.45.97.14`, board DHCP
  `10.45.97.194`. `secrets.h` already points at `http://10.45.97.14:8001`.
- Live mode does not run SNTP, so **PIN expiry is disabled in the demo live mode**.
  The headless image syncs time at boot; do not read demo expiry results as real.
- The hotspot does deauth the ESP32 (`reason=201/202`); the bench reconnect loop
  recovers it, but expect a few seconds of outage after a drop.

### 8.5 Open after this session

1. **Return reliability** — three runs now: 2.0 s, never, never. Repeat the
   cycle 10× and count. A fail-secure lock that stays open is a demo risk.
2. ~~Pulse choice~~ — decided: **1400 twice, then 1800 ms**, because the first relay activation often does not conduct.
3. **Relay reporting and dedupe** — server change, not done (see 8.3).
4. **SNTP in live mode** — gap in the demo image; worth adding so expiry is testable.
5. **First pulse never actuates.** Three runs (1200, 1200, 1400 ms) missed, and
   the 1800 ms retry then opened the bolt at ~1200 ms — faster than the first
   pulse lasted. That rules out a slow actuator and points at the relay's `NO`
   contact or its wiring not closing on the first activation. Re-seat or
   replace the module; do not paper over it with a longer first pulse.

### 8.7 Physical keypad + camera

The courier flow runs on the box's own 5×4 keypad. The camera page only
publishes the face verdict — it has no PIN field — and can be open on a laptop
or phone. It turns the camera on when a PIN entry starts and stops the stream
when the board reports the unlock:

| Step | Where |
|---|---|
| MediaPipe face verdict → `POST /api/v1/face-result` | `/camera` page (heartbeat every 3 s) |
| PIN typed on the keypad, `N` to submit | board, menu `N` mode |
| Board asks `GET /api/v1/box/{id}/face` | device token, 10 s freshness window |
| Verify locally, then pulse the lock | board |

Face first, PIN second: a missing or stale verdict returns before
`pinStore.verify`, so a failed face check does **not** burn the single-use PIN.
Because the page only heartbeats while it is visible, a backgrounded tab or a
locked phone lets the verdict expire — that is the intended fail-closed path,
not a bug.

**Hazard found the hard way.** `N` pressed while the board was still in live
mode is ignored (only `S` is read there), so the first PIN digit landed on the
menu, where `4` is the relay test — the bolt opened with no PIN at all. Relay
keys (`4 P A Q D`) now need a second press within 5 s, live mode logs
`[live] key 'x' ignored; press S first`, and the LCD shows the same.

The RGB now shows the whole box, not just typing: the priority table and the
trigger for every state are in [`docs/led-states.md`](led-states.md). The bench
live loop also uses a **1 s** poll window (`Protocol::setPollWait(1)`), so `S`
is read within about a second instead of up to twenty; the headless image
keeps the compile-time 20 s.

A spent or expired PIN no longer needs a manual `*`: when the menu sees the
PIN go from usable to used/expired it prints `[menu] PIN spent/expired;
auto-live in 4 s` and enters live mode, so the next `issue_pin` from the
dashboard or Telegram lands. Any key in that four-second window cancels the
return; the one-shot does not re-arm until another PIN is spent, so `S` still
gives you the menu.

Measured with the physical keypad: the 1200 ms attempt did not move the bolt,
the 1800 ms fallback opened it at 1210 ms.

### 8.8 Future improvement — relay contact reliability

**Symptom.** The first pulse after the lock has been sitting never actuates.
The next identical pulse opens the bolt at ~1180–1210 ms.

| Run | Pulse 1 | Result | Pulse 2 | Result |
|---|---|---|---|---|
| 1 | 1200 ms | no movement | 1800 ms | open at 1210 ms |
| 2 (keypad) | 1200 ms | no movement | 1800 ms | open at 1210 ms |
| 3 | 1400 ms | no movement | 1800 ms | open at 1200 ms |
| 4 | 1400 ms | no movement | **1400 ms** | open at 1180 ms |

Run 4 is the decisive one: a 1400 ms pulse missed and the *same* 1400 ms pulse
immediately after succeeded. Stroke time cannot explain that — the first
activation is not delivering current. The suspect is the contact side (`NO`
terminal, screw, or the module's contact), which is the same fault that made
`NC` work while `NO` failed before the move.

**Why it matters beyond the bench**

- The bench ladder (1400 / 1400 / 1800 ms) hides it, at the cost of roughly 2 s
  of dead time and two coil energises per unlock.
- **The headless image has no lock-sense switch**, so it cannot retry. A flaky contact
  means the first unlock silently does nothing — the user presses the PIN again
  and the second one works, which looks like a software bug.

**Options, cheapest first**

1. Re-seat and clean the `NO` terminal (fresh copper, tight screw); re-run `P`
   and expect `attempt 1: 1400 ms was enough`.
2. Replace the relay module. Combine with the 3.3 V-compatible driver noted in
   section 6, since the opto input is already marginal at 3.3 V.
3. If the module is kept, add an NPN driver (or Schottky + 10 kΩ pull-up) so
   the ESP32 never sources current into a 5 V input.
4. Once the contact is trustworthy, collapse the ladder to a single 1400 ms
   pulse and keep the sense check only as a safety net.

**Do not** treat this as a timing problem. Three different durations failed on
the first pulse; lengthening it changes nothing but the heat in the coil.
