#pragma once

// Bench-test wiring for the ESP32-S3 test firmware (N16R8, native USB-JTAG).
//
// The production firmware only drives the relay (config.h). These pins are
// for the bench test firmware and must not be added to the production path.
//
// ESP32-S3 pin policy for this map:
//   - avoid GPIO19/20 (native USB D-/D+)
//   - avoid GPIO0/3/45/46 (strapping / JTAG select)
//   - avoid GPIO26..37 (SPI flash and octal PSRAM on N16R8)
//   - avoid GPIO43/44 (UART0 TX/RX, kept free for the console)
//
// Keypad: the same 5x4 membrane keypad used in the lab9 project. That project
// wires header pins 1-4 as columns and 5-9 as rows. The keypad ribbon is one
// 9-wire group, so it plugs into the physically consecutive DevKitC-1 J1 run
// J1 pins 4-12: GPIO4, 5, 6, 7, 15, 16, 17, 18, 8.
//
//   keypad pin 1 -> GPIO4   (column 0)   J1-4
//   keypad pin 2 -> GPIO5   (column 1)   J1-5
//   keypad pin 3 -> GPIO6   (column 2)   J1-6
//   keypad pin 4 -> GPIO7   (column 3)   J1-7
//   keypad pin 5 -> GPIO15  (bottom row) J1-8
//   keypad pin 6 -> GPIO16               J1-9
//   keypad pin 7 -> GPIO17               J1-10
//   keypad pin 8 -> GPIO18               J1-11
//   keypad pin 9 -> GPIO8   (top row)    J1-12
//
// The keypad's row wires run bottom-to-top (pin 5 = bottom, pin 9 = top),
// so the logical row array below is reversed relative to the header order:
// logical row 0 (top) = GPIO8, row 1 = GPIO18, row 2 = GPIO17,
// row 3 = GPIO16, row 4 (bottom) = GPIO15.
//
// If the keys come out scrambled, adjust the row/column order here; the key
// map below matches the physical layout from the lab9 project.

#define TB_KP_ROWS 5
#define TB_KP_COLS 4
#define TB_KP_ROW_PINS {8, 18, 17, 16, 15}
#define TB_KP_COL_PINS {4, 5, 6, 7}

// Relay moved off GPIO18 because the keypad ribbon owns the J1 4-12 run.
// Production still uses GPIO18; this is the bench-only relay pin.
#define TB_RELAY_PIN 47

// Active buzzer: the only one on the bench is the alarm siren on GPIO12
// (shared with BOARD_ALARM_PIN). Drive HIGH for on. Change to 0 only if the
// module is active-low; the test menu beeps on entry so the polarity is obvious.
#define TB_BUZZER_PIN 12
#define TB_BUZZER_ACTIVE_HIGH 1

// XG-07E lock feedback: the yellow/blue pair is a dry micro-switch that is
// closed when the bolt is extended (locked). Wire yellow -> this GPIO and
// blue -> GND; the internal pull-up makes locked = LOW, unlocked = HIGH.
// Bench-only: the production image has no lock sensor.
#define TB_LOCK_SENSE 11
#define TB_LOCK_SENSE_LOCKED LOW

// 16x2 I2C LCD (PCF8574 backpack, default address 0x27).
// GPIO9/10 are free after the keypad block (adjacent on J1 pins 15-16).
#define TB_LCD_I2C_ADDR 0x27
#define TB_LCD_COLS 16
#define TB_LCD_ROWS 2
#define TB_LCD_SDA 9
#define TB_LCD_SCL 10

// GPIO2 is no longer a plain status LED: it is the blue channel of the PIN
// state RGB LED (see board_pins.h). The DevKitC-1's addressable LED on
// GPIO48 is still not driven.
