# Bench session — relay + XG-07E lock

Record of the bench bring-up of the relay channel and the lock on the
ESP32-S3 testbench image. Problems, what was tried, what fixed it, and what
is still open.

- **Board:** ESP32-S3 N16R8, `[env:testbench]`, native USB (`303a:1001`) on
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
| `P` (serial) / `A` (keypad) | One 1200 ms lock pulse with a sense trace |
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

1. Bench pulse is **1200 ms**; menu `4` is forbidden while the lock is wired.
2. The relay is driven **open-drain** in the testbench image.
3. Lock feedback is **bench-only** (GPIO11); the production image keeps no lock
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
