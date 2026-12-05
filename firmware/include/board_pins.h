#pragma once

// Board-level peripherals shared by the headless image (main.cpp) and the
// demo image (testbench_main.cpp, the default build).
//
// Demo-only devices (keypad, LCD, lock sense, UI beep) live in
// testbench_pins.h; the relay pin lives in config.h because the two builds
// disagree about it.
//
// ESP32-S3 DevKitC-1 (N16R8, native USB) pin policy:
//   GPIO19/20    native USB D-/D+            never reuse
//   GPIO0/3/45/46 strapping / JTAG select    avoid
//   GPIO26..37   SPI flash + octal PSRAM     never reuse
//   GPIO43/44    UART0 console               keep free
//   GPIO39..42   external JTAG (unused here; the built-in USB-JTAG that we
//                actually use is on 19/20, so these are ordinary GPIOs)
//
// The classic ESP32 DevKit V1 (env:esp32doit-devkit-v1) has none of these
// free - GPIO1 is UART0 TX and GPIO2 is a strapping pin there - so the whole
// sensor suite compiles out on that target and the S3 stays the real board.

#include <Arduino.h>

#if defined(CONFIG_IDF_TARGET_ESP32S3)
#define BOARD_SENSORS 1
#else
#define BOARD_SENSORS 0
#endif

#if BOARD_SENSORS

// ---------- Lid: plain 2-wire photoresistor ----------
// Direct mode: the LDR is the only part, between the pin and GND, and the
// ESP32's internal pull-up (~45 k) is the fixed divider leg.
//
//   GPIO1 (INPUT_PULLUP) ── LDR ── GND
//
// Light lowers the LDR, so the pin is pulled low when the lid is open and
// sits high in a dark closed box. The pull-up is loose (~30-80 k), so this
// reading is coarser than a 10 k divider; calibrate with menu C.
//
// Set BOARD_LDR_USE_PULLUP to 0 to use an external divider instead:
//   GPIO1 ── LDR ── 10 k ── GND   (with the LDR to 3.3 V on the other leg)
#define BOARD_LDR_USE_PULLUP 1
#define BOARD_LDR_PIN 1                 // ADC1_CH0
#define BOARD_LDR_THRESHOLD 400         // bench: finger ~650-1277, light ~140; recalibrate in the real box
#define BOARD_LDR_HYSTERESIS 200
#define BOARD_LDR_OPEN_IS_LOW 1         // direct mode: light pulls the raw value down
#define BOARD_LDR_KNOWN_MS 1000         // readings must exist this long first

// ---------- Theft: MPU6050 on the shared I2C bus ----------
// AD0 -> GND selects 0x68. VCC 3.3 V (the LCD backpack must also run at 3.3 V
// if both are fitted, otherwise its pull-ups put 5 V on these lines).
#define BOARD_I2C_SDA 9
#define BOARD_I2C_SCL 10
#define BOARD_IMU_ADDR 0x68

#define BOARD_TAMPER_ARM_MS 10000       // quiet time after the lid closes
#define BOARD_TAMPER_TILT_DEG 15.0f     // sustained deviation from the armed pose
#define BOARD_TAMPER_TILT_MS 1500
#define BOARD_TAMPER_SHOCK_G 0.80f      // |a| - 1 g
#define BOARD_TAMPER_SHOCK_WINDOW_MS 600
#define BOARD_TAMPER_SHOCK_COUNT 2      // two spikes inside the window
#define BOARD_TAMPER_FORCED_OPEN 1      // lid opened with no unlock in the grace window
#define BOARD_TAMPER_GRACE_MS 30000     // a commanded unlock excuses the lid for this long

// ---------- Dedicated alarm buzzer ----------
// KY-012 active buzzer: 3 pins (S, +V, GND), 3.3-5 V, 30 mA, 85 dB at 2.5 kHz.
// It has its own oscillator, so S is a plain enable: steady HIGH = sound. Power
// +V from the 5 V rail (or 3.3 V) and drive S from the GPIO - the module is
// built for a direct logic drive. Set BOARD_ALARM_PASSIVE for a KY-006 instead
// and the same pin becomes a 2.7 kHz LEDC tone.
#define BOARD_ALARM_PIN 12
#define BOARD_ALARM_PASSIVE 0
#define BOARD_ALARM_FREQ 2700           // only used by a passive buzzer
#define BOARD_ALARM_ON_MS 2000
#define BOARD_ALARM_OFF_MS 1000
#define BOARD_ALARM_MAX_MS 60000        // siren cap; the LED keeps flashing

// ---------- Status LEDs ----------
// PIN LED: one KY-016 RGB (4 pins, common cathode, Vf 1.8 V red / 2.8 V
// green-blue). The module normally carries its own resistors; if not, add
// 180 R red and 100 R green/blue. One LEDC channel per colour.
//
// FACE LED: a normal 2-pin LED. Base = steady on when a fresh camera verdict
// exists; success = three quick flashes. Default wiring is 3.3 V sourcing:
//   GPIO41 -> 220 R -> LED -> GND
// To run it from the 5 V rail instead (brighter, and the GPIO only sinks):
//   5 V -> 220 R -> LED -> GPIO41, then set ACTIVE_LOW to 1.
#define BOARD_PIN_LED_R 38
#define BOARD_PIN_LED_G 39
#define BOARD_PIN_LED_B 40
#define BOARD_FACE_LED_PIN 41
#define BOARD_FACE_LED_ACTIVE_LOW 0

#endif  // BOARD_SENSORS
