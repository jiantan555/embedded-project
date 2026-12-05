# RGB state light — reference

One KY-016 RGB on GPIO 38/39/40 (common cathode) is the box's state light.
It shows the most urgent thing that is true; colour is the category and the
pattern is the urgency. This is the canonical table — keep it in step with
`Sensors::applyLeds()` in `firmware/src/sensors.cpp`.

## Priority

Higher rows always win. The alarm and the boot self-test sit above the rest.

| # | State | Colour / pattern | Meaning |
|---|---|---|---|
| 1 | alarm | red, 250 ms flash | tamper; overrides everything |
| 2 | boot self-test | R → G → B → white, 300 ms each | wiring check |
| 3 | locked out | red, two short flashes, pause | 3 wrong, 5 min |
| 4 | PIN ok | green solid, 2.5 s | PIN verified |
| 5 | PIN fail | red solid, 2.5 s | rejected, attempts remain |
| 6 | no face | cyan fast flash | verdict missing; PIN not consumed |
| 7 | waiting face | cyan slow pulse | camera starting, up to 6 s |
| 8 | verifying | white solid | PBKDF2 on the board |
| 9 | typing | blue, brighter per digit | PIN entry |
| 10 | offline | amber fast flash | Wi-Fi / relay unreachable |
| 11 | live | purple slow pulse | long-poll running |
| 12 | PIN ready | green, dim slow pulse | menu, PIN waiting |
| 13 | PIN spent | amber, half-second flash | used or expired, reissue |
| 14 | no PIN | white, very dim pulse | menu, nothing issued |

An ok/fail result holds for 2.5 s and then falls back to whatever is true now
(menu state, live link) instead of going dark. The menu refreshes its state
once a second so an expiring lockout or a used PIN does not leave an old
colour on.

## How to see each state on the bench

| State | Trigger |
|---|---|
| alarm | menu `T` (3 s test); `V` silences and clears |
| boot self-test | reset or power-cycle |
| locked out | 3 wrong PINs with a fresh face, or menu `9` |
| PIN ok | correct PIN, fresh face |
| PIN fail | wrong PIN, fresh face (attempts remain) |
| no face | `N`, six digits, `N`, with `/camera` closed or stale |
| waiting face | `N`, six digits, `N`, with `/camera` open |
| verifying | visible briefly at the same submit |
| typing | `N`, then digits |
| offline | `*` with Wi-Fi down, or the boot before association |
| live | `*` with Wi-Fi up, or automatically 4 s after a PIN is spent/expired |
| PIN ready | menu with an active PIN |
| PIN spent | menu after a successful unlock; auto-live 4 s later |
| no PIN | revoke the PIN from the dashboard, then `S` back to the menu |

When the menu sees the PIN go from usable to used/expired it arms a one-shot
return to live mode (`[menu] auto-live: waiting for the next PIN`) so the next
`issue_pin` command lands without pressing `*`. Any key in the four-second
window cancels it, and pressing `S` in live mode does not re-arm it.

## Face LED (separate, GPIO 41)

| State | Signal |
|---|---|
| no verdict / no Wi-Fi | off |
| stale (verdict older than 10 s) | one short blink per second |
| base (fresh face) | steady on |
| success | three quick flashes, then steady |

The face LED is refreshed every 2.5 s **only while the PIN buffer is empty**.
An HTTP GET blocks for up to a second, so wait for the LED to come on, then
type.

## Code

| File | Role |
|---|---|
| `firmware/src/sensors.h` | `PinLedState`, `FaceLedState` |
| `firmware/src/sensors.cpp` | `applyLeds()`, `setPinState()`, hold/pending logic |
| `firmware/src/testbench_main.cpp` | menu state refresh, PIN/live/offline transitions |
| `firmware/src/main.cpp` | production link/actuation/PIN-state driver |

The alarm and the self-test are owned by the sensor task; the sketch only
requests the PIN/link states. A state is a byte write from the sketch and is
painted by the 50 Hz task, so no call blocks the loop.
