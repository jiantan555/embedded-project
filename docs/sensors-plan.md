# Lid, tamper and status indicators — plan

New bench hardware on the ESP32-S3 N16R8:

| Device | Part | Job | Interface |
|---|---|---|---|
| Photoresistor | **plain 2-wire LDR** (internal pull-up) | Is the lid closed? Feeds `door_open` telemetry | 1 analog pin |
| Gyro | **MPU6050 / GY-521** | Theft: tilt, shock, lid forced open | I2C, 0 new pins |
| Alarm buzzer | **KY-012** active | Dedicated siren (separate from the UI beep) | 1 digital pin |
| PIN LED | **KY-016** RGB | Full state light: idle / ready / typing / face / outcome / link | 3 PWM pins |
| Face LED | **normal 2-pin LED** | Base (ready) and success | 1 digital pin |

The borrow form (`2110356`) covers the MPU6050; the KY-016 and KY-012 come
from the same list. The LDR is a bare photoresistor with no module and no
external resistor: the ESP32's internal ~45 kΩ pull-up is the other divider
leg.

> **Direct mode is coarse.** The internal pull-up is roughly 30–80 kΩ and
> drifts with temperature, so the threshold is per board. If the lid reading
> turns out too soft, one 10 kΩ resistor (the alternate divider) fixes it —
> `BOARD_LDR_USE_PULLUP 0`.

Everything below is implemented in `firmware/include/board_pins.h`,
`firmware/src/sensors.h` and `firmware/src/sensors.cpp`, and wired into both
`testbench_main.cpp` (bench image) and `main.cpp` (production image).

## 1. Pin map

### New signals

| Signal | GPIO | Mode | Notes |
|---|---|---|---|
| LDR | **1** | ADC1_CH0, 12-bit, 11 dB | LDR to GND, internal pull-up as the other leg |
| MPU6050 `SDA` | **9** | I2C | shared with the LCD backpack (0x27) |
| MPU6050 `SCL` | **10** | I2C | |
| Buzzer `S` | **12** | digital out | KY-012 active buzzer, steady HIGH = sound |
| PIN LED `R` | **38** | LEDC ch1 | KY-016 RGB |
| PIN LED `G` | **39** | LEDC ch2 | |
| PIN LED `B` | **40** | LEDC ch3 | |
| Face LED | **41** | digital out | normal LED, base / success |
| spare | 2, 13, 14, 42, 48 | — | 48 is the DevKit's onboard RGB |

### Already taken on this board

| Use | GPIO |
|---|---|
| Relay (bench / production) | 47 / 18 |
| Lock sense (bench only) | 11 |
| Keypad columns | 4, 5, 6, 7 |
| Keypad rows | 8, 18, 17, 16, 15 |
| UI beep | 21 |
| Native USB D-/D+ | 19, 20 — never |
| SPI flash + octal PSRAM | 26–37 — never |
| UART0 console | 43, 44 |
| Strapping / JTAG select | 0, 3, 45, 46 |

Why these: GPIO1 is the only free ADC1 pin (2, 4–10 are keypad/I2C/status).
The PIN RGB takes the adjacent run 38–40 and the face LED sits next to it on
41. GPIO39–42 are the *external* JTAG pins; the built-in USB-JTAG we actually
use is on 19/20, so these are ordinary GPIOs here (external JTAG debugging is
given up).

## 2. Wiring

Visual, printable version of this section: **`docs/sensor-wiring.html`**.

```text
GPIO1 (INPUT_PULLUP) ── LDR ── GND
                                    MPU6050 VCC ── 3V3
                                    MPU6050 GND ── GND
                                    MPU6050 SDA ── GPIO9
                                    MPU6050 SCL ── GPIO10
                                    MPU6050 AD0 ── GND   (address 0x68)

GPIO12 ── KY-012 S                  KY-012 + ── 5V
                                    KY-012 − ── GND

GPIO38 ── PIN LED R                 GPIO41 ── 220R ── FACE LED ── GND
GPIO39 ── PIN LED G
GPIO40 ── PIN LED B
          PIN LED − ── GND
```

Rules that matter:

- **The LDR is direct**: one leg to GPIO1, the other to GND, nothing else.
  The internal pull-up (~45 kΩ) is the top leg, so light pulls the raw value
  down and a dark closed box reads high.
- **The core disables that pull-up on `analogRead()`.** `analogRead()` calls
  `pinMode(pin, ANALOG)` on every sample, which clears the pad pull-up. The
  firmware therefore configures the ADC channel once and reads it with
  `adc1_get_raw()`, which leaves the pull-up in place.
- **MPU6050 at 3.3 V.** A GY-521 powered at 5 V pulls SDA/SCL up to 5 V; at
  3.3 V the onboard regulator still runs the chip (≈3.0 V) and the bus stays
  in spec. AD0 to GND selects 0x68.
- **KY-012 drives itself.** It is an *active* buzzer: 3 pins, 2.5 kHz, 85 dB,
  its own oscillator and driver. `S` is a plain enable, so the GPIO drives it
  directly — no transistor, unlike a bare buzzer. Power `+` from the 5 V rail
  (or 3.3 V); the 30 mA flows from `+`, not from the signal pin.
- **KY-016 is 4 pins, common cathode** (R, G, B, −). The module normally
  carries its own series resistors; if yours has bare LEDs, add 180 Ω red and
  100 Ω green/blue. Green/blue are dim at 3.3 V either way (Vf ≈ 2.8 V).
- **The face LED is a normal 2-pin LED**: GPIO41 → 220 Ω → LED → GND, ~5 mA.
  For a 5 V feed instead, wire 5 V → 220 Ω → LED → GPIO41 and set
  `BOARD_FACE_LED_ACTIVE_LOW` to 1; the GPIO then only sinks current.
- **One ground node**: PSU −, relay GND, ESP32 GND, buzzer GND, LED GND.

## 3. Behaviour

### Lid (plain LDR, internal pull-up)

- Wiring: `GPIO1 (INPUT_PULLUP) ── LDR ── GND`. **Light = low raw, dark =
  high**; a closed box reads high.
- 3:1 exponential filter plus 300-count hysteresis, so a shadow does not flap
  the state.
- `BOARD_LDR_THRESHOLD` is the per-box threshold. Bench value is 400 (light
  ≈ 140, finger ≈ 650–1277); recalibrate in the real box. Menu `C` prints the
  raw value and suggests `(min + max) / 2`.
- For the external 10 kΩ divider instead, set `BOARD_LDR_USE_PULLUP` to 0 and
  `BOARD_LDR_OPEN_IS_LOW` to 0 (light then reads high).
- The state is reported as `door_open` in telemetry and shown on the dashboard.

### Theft (MPU6050)

| Rule | Threshold | Notes |
|---|---|---|
| Arm | lid closed, quiet for 10 s | baseline pose captured at arm time |
| Disarm | lid open, or any unlock | re-arms 10 s after the lid closes |
| Tilt | > 15° from the armed pose for 1.5 s | filtered acceleration vector |
| Shock | \|a\| − 1 g > 0.8 g, twice in 600 ms | raw magnitude, 60 ms refractory |
| Forced lid | lid opens with no unlock in the last 30 s | the light sensor earns its keep |
| Siren | 2 s on / 1 s off, max 60 s | LEDs keep flashing after the cap |
| Clear | menu `V` (bench) | no relay, no unlock, ever |

Arming only while closed is what keeps a parcel being dropped in from raising
the alarm. The alarm never energises the relay: theft response is sound and
audit, not opening the box.

### LED states

The RGB is the box's state light, not just a typing bar. It shows the most
urgent thing that is true; colour is the category and the pattern is the
urgency. One LED cannot show seven machines at once, so the priority is fixed:

| # | PIN RGB state | Colour / pattern | Meaning |
|---|---|---|---|
| 1 | alarm | red, 250 ms flash | tamper; overrides everything |
| 2 | boot self-test | R → G → B → white, 300 ms each | wiring check |
| 3 | locked out | red, two short flashes, pause | 3 wrong, 5 min |
| 4 | accepted | green solid, 2.5 s | PIN verified |
| 5 | wrong PIN | red solid, 2.5 s | rejected, attempts remain |
| 6 | no face | cyan fast flash | verdict missing; PIN not consumed |
| 7 | waiting for face | cyan slow pulse | camera starting, up to 6 s |
| 8 | verifying | white solid | PBKDF2 on the board |
| 9 | typing | blue, brighter per digit | PIN entry |
| 10 | offline | amber fast flash | Wi-Fi / relay unreachable |
| 11 | live | purple slow pulse | long-poll running |
| 12 | PIN ready | green, dim slow pulse | menu, PIN waiting |
| 13 | PIN spent | amber, half-second flash | used or expired, reissue |
| 14 | no PIN | white, very dim pulse | menu, nothing issued |

An accepted/wrong result holds for 2.5 s and then falls back to whatever is
true now (menu state, live link) instead of going dark. The alarm and the
self-test sit above the state machine and override it.

The face LED stays separate and keeps its own vocabulary:

| LED | State | Signal |
|---|---|---|
| Face | no verdict / no Wi-Fi | off |
| Face | stale (verdict older than 10 s) | one short blink per second |
| Face | base (fresh face) | steady on |
| Face | success | three quick flashes, then steady |

The face LED is refreshed every 2.5 s **only while the PIN buffer is empty**.
An HTTP GET blocks for up to a second and a digit pressed during that window
would be lost, so the rule on the bench is: wait for the LED to come on, then
type.

## 4. Firmware layout

| File | Role |
|---|---|
| `firmware/include/board_pins.h` | the pin map above, gated to the S3 |
| `firmware/src/sensors.h` | `Sensors` API: lid, tamper, LEDs, I2C lock |
| `firmware/src/sensors.cpp` | sampling task, MPU6050 driver, siren, PWM |
| `firmware/src/testbench_main.cpp` | menu `C`/`G`/`T`/`V`, PIN/face LEDs |
| `firmware/src/main.cpp` | init, `door_open` + `tamper` telemetry |
| `firmware/src/protocol.cpp` | `postTelemetry()` (5 s timeout, best effort) |

Two decisions worth knowing:

1. **Sampling runs in its own FreeRTOS task (50 Hz, core 1).** The command
   long-poll blocks the Arduino loop for up to 20 s; an alarm that only works
   between polls is not an alarm. The task owns the LDR, the IMU, the siren
   and the LEDs; it never touches the relay, the PIN store or the protocol.
2. **The I2C bus is shared with the LCD**, so every `Wire` user takes
   `Sensors::i2cLock()` for the whole transaction. A skipped LCD frame is
   better than interleaved bytes.

The classic ESP32 env (`esp32doit-devkit-v1`) has no free pins for any of
this: `BOARD_SENSORS` is 0 there and the suite compiles to no-ops.

## 5. Telemetry

| Field | When | Relay |
|---|---|---|
| `door_open` | on change, on boot, every 60 s | already allow-listed |
| `event: "tamper"` | when the alarm first fires | becomes `device_tamper` |
| `event: "door_open"` / `"door_closed"` | on a lid change | `device_door_*` |

No relay change was needed: `door_open` and `event` are already accepted, and
the dashboard now has labels for the three new event names. Telemetry carries
no PIN material (invariant 3), and `postTelemetry` gives up after 5 s so a
dead relay cannot delay an actuation.

## 6. Bench test

| Step | Do | Expect |
|---|---|---|
| 1 | power up | PIN RGB cycles R / G / B / white; face LED blinks |
| 2 | `1` | I2C scan lists `0x68 (MPU6050)` |
| 3 | `C` | `raw=… lid=OPEN/closed`; open and close the lid, note min/max, set `BOARD_LDR_THRESHOLD` to the midpoint |
| 4 | `G` | `a≈1.00 g tilt≈0.0 armed=0`; close the lid, wait 10 s → `armed=1` |
| 5 | `G`, then tilt or shake the closed box | `alarm=1`, siren, PIN RGB flashes red |
| 6 | `V` | siren stops, alarm cleared |
| 7 | `T` | 3 s siren + LED flash (wiring check) |
| 8 | `N`, wait for the face LED to come on, type the PIN | PIN LED green, bolt opens, face LED flashes |
| 9 | dashboard | door card follows the lid; a tamper shows in events |

### Bench results (2026-12-04, ESP32-S3 DevKitC-1)

| Item | Measured |
|---|---|
| LDR, lid open in room light | raw 121–201 (≈140) |
| LDR, finger pressed over the cell | raw 650–1277 |
| Threshold used on the bench | 400, hysteresis 200 |
| MPU6050 | `0x68` found; 0.96 g at rest; tilt 0.0° |
| Tamper arm | `armed=1` 10 s after the lid read closed |
| Tamper trigger | 2.26 g shock → `alarm=1`, reason `shock`; `V` cleared it |
| Siren, PIN RGB (R/G/B/white), face LED | all three confirmed by eye and ear |
| Telemetry | `tamper` attempted; skipped with "no Wi-Fi" in bench mode |

**Pull-up gotcha.** `gpio_set_pull_mode(GPIO_PULLUP_ONLY)` is not enough on
this pad: it sets the pull bit but leaves the input buffer off, so the divider
has no top leg and the ADC reads 0 in every light. Enable both with
`pinMode(pin, INPUT_PULLUP)` after `adc1_config_channel_atten()`; the raw ADC
read (`adc1_get_raw()`) leaves the pad alone, whereas `analogRead()` re-runs
`pinMode(ANALOG)` and drops the pull-up on every sample.

**The 400 threshold is a bench placeholder.** It is set for a finger cover and
must be recalibrated in the real box. The interior is not guaranteed dark: the
DevKit power LED, the PIN RGB, the face LED and the LCD backlight all sit
inside. Measure `C` with the electronics running and the lid shut, then set the
midpoint. If that gap is too small, fit the 10 kΩ divider
(`BOARD_LDR_USE_PULLUP 0`) or shield the LDR from the board LEDs with a short
black tube aimed at the lid gap.

**Face LED.** GPIO41 → LED → GND, active-high; a bare LED needs 220 Ω (~6 mA).
Only the boot blink was exercised — the steady "base" and three-flash
"success" states still need the camera + keypad flow.

## 7. Risks / open

- **Green and blue are dim at 3.3 V.** The KY-016's forward voltage is 2.8 V,
  so even 100 Ω leaves only a few mA. Accept it on the bench; for a bright
  enclosure run the PIN RGB from 5 V through a ULN2003/2N7000 (and invert the
  logic) if the colours matter.
- **The face LED has no colour.** Base/success are encoded by steady/flash, so
  a bi-colour LED would be the upgrade if you want red/green at a glance.
- **Direct mode is only as good as the internal pull-up.** It is ~45 kΩ
  nominal, 30–80 kΩ spread, and the ADC wants a source below ~10 kΩ, so the
  reading is noisier than a 10 kΩ divider. It also only works if the pad's
  input buffer is enabled (`pinMode(INPUT_PULLUP)`, not just
  `gpio_set_pull_mode`). If the open/closed values sit too close together,
  fit the 10 kΩ and flip `BOARD_LDR_USE_PULLUP` to 0.
- **The LDR threshold is per box.** Recalibrate whenever the lid, the gasket or
  the room light changes; menu `C` makes it a 30-second job.
- **The MPU6050 must be rigidly mounted** to the box, not to a loose board, or
  tilt thresholds become meaningless.
- **The alarm can only be cleared locally** (menu `V`). Remote silence and a
  relay-side alarm acknowledgement are not implemented; a `clear_alarm`
  command would be the natural next step.
- **Reporting still waits for the long-poll.** The alarm is immediate; the
  dashboard event can be up to 20 s late.
- **Unrelated but still open:** the relay's first pulse after idle does not
  actuate (`docs/bench-lock-session.md` §8.8). Fix the contact before judging
  any unlock-path work.
