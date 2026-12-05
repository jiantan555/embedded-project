#pragma once

#include <Arduino.h>

#include "board_pins.h"

// What the two status LEDs say. PIN is RGB; the face indicator is a single
// LED with a base (ready) state and a success flash.
//
// The RGB is the box's state light, not just a typing indicator. It shows the
// most urgent thing that is true, in this order:
//   alarm > outcome (ok/fail/locked) > PIN session (typing/face/verify) >
//   link (offline/live) > idle PIN status (ready/spent/none) > off.
// Colour is the category, the pattern is the urgency; see applyLeds().
enum class PinLedState : uint8_t {
  Off,          // no LED role (before setup)
  IdleNoPin,    // menu, no PIN issued
  IdleReady,    // menu, PIN active and fresh
  IdleSpent,    // menu, PIN used or expired: reissue needed
  Live,         // long-poll running
  Offline,      // Wi-Fi / relay unreachable
  Typing,       // PIN entry, brightness follows the digit count
  WaitFace,     // PIN submitted, waiting for a camera verdict
  NoFace,       // verdict missing at submit; PIN not consumed
  Verify,       // PBKDF2 running
  Ok,           // PIN accepted
  Fail,         // PIN rejected, attempts remain
  LockedOut     // lockout active
};
enum class FaceLedState : uint8_t { Off, Stale, Base, Success };

// Lid, theft/tamper and the two status LEDs.
//
// On the S3 the sampling loop runs in its own FreeRTOS task: the command
// long-poll blocks the Arduino loop for up to POLL_WAIT_S, and an alarm that
// only works between polls is not an alarm. The task owns the LDR, the IMU,
// the alarm buzzer and the LED PWM; it never touches the relay, the PIN store
// or the protocol.
//
// The I2C bus is shared with the (optional) LCD backpack, so every Wire user
// in the sketch must hold i2cLock() for the duration of a transaction.
class Sensors {
 public:
  // Call after Wire.begin(BOARD_I2C_SDA, BOARD_I2C_SCL).
  bool begin();

  // ---- lid -------------------------------------------------------------
  bool doorKnown() const { return door_known_; }
  bool doorOpen() const { return door_open_; }
  int lightRaw() const { return ldr_raw_; }

  // ---- IMU / tamper ----------------------------------------------------
  bool imuOk() const { return imu_ok_; }
  bool armed() const { return armed_; }
  bool alarmActive() const { return alarm_; }
  float tiltDeg() const { return tilt_deg_; }
  float accelG() const { return accel_g_; }

  // A commanded unlock: the lid may open without it being forced entry.
  void noteUnlock();
  // Stop the siren and clear the alarm flag. The audit event is already sent.
  void silenceAlarm();
  // Consume the tamper reasons since the last call.
  // bit 0 tilt, bit 1 shock, bit 2 lid forced open.
  uint8_t takeTamperCause();

  // Cross-task event queue. The sensor task produces; the Arduino loop
  // consumes. A queue is used instead of shared flags so a short event (a lid
  // that opens and closes between two loop iterations) is not lost.
  struct Event {
    enum Type : uint8_t { DoorOpened, DoorClosed, Tamper, AlarmSilenced } type;
    uint8_t cause = 0;
    uint32_t ms = 0;
  };
  bool pollEvent(Event &event);

  // ---- status LEDs -----------------------------------------------------
  void setPinState(PinLedState state);
  void setPinDigits(uint8_t count);
  void setFaceState(FaceLedState state);
  void ledSelfTest();
  void alarmSelfTest(uint16_t ms);

  // ---- shared I2C bus --------------------------------------------------
  bool i2cLock(uint32_t timeout_ms = 100);
  void i2cUnlock();

 private:
  static void taskEntry(void *arg);
  void sample();
  void applyLeds(uint32_t now);
  void writeFaceLed(bool on);
  void setRgb(uint8_t r, uint8_t g, uint8_t b);
  void trigger(uint8_t cause, uint32_t now);
  void captureBaseline();
  int readLdr();
  bool imuRead(uint8_t reg, uint8_t *buf, uint8_t len);
  bool imuWrite(uint8_t reg, uint8_t value);

  // Cross-task state: written by the sensor task, read by the sketch.
  volatile bool door_known_ = false;
  volatile bool door_open_ = false;
  volatile int ldr_raw_ = 0;
  volatile bool imu_ok_ = false;
  volatile bool armed_ = false;
  volatile bool alarm_ = false;
  volatile float tilt_deg_ = 0;
  volatile float accel_g_ = 0;
  volatile uint32_t alarm_start_ms_ = 0;
  volatile uint32_t unlock_ms_ = 0;
  volatile uint8_t tamper_cause_ = 0;

  // Written by the sketch, read by the sensor task.
  volatile uint8_t pin_state_ = 0;   // PinLedState
  volatile uint8_t pending_pin_state_ = 0;  // resumes after an ok/fail hold
  volatile uint8_t pin_digits_ = 0;
  volatile uint8_t face_state_ = 0;  // FaceLedState
  volatile uint32_t face_success_ms_ = 0;
  volatile uint32_t led_hold_until_ = 0;
  volatile uint32_t test_until_ = 0;
  volatile uint32_t selftest_start_ = 0;

  // Task-private state.
  uint32_t boot_ms_ = 0;
  uint32_t ldr_ema_ = 0;
  uint32_t closed_at_ = 0;
  float ax_ = 0, ay_ = 0, az_ = 0;          // low-passed accel vector
  float bx_ = 0, by_ = 0, bz_ = 0;          // armed pose, normalised
  bool baseline_ok_ = false;
  uint32_t tilt_start_ms_ = 0;
  uint32_t shock_window_ms_ = 0;
  uint32_t last_shock_ms_ = 0;
  uint8_t shock_count_ = 0;
  bool buzz_on_ = false;

  void *i2c_mutex_ = nullptr;  // SemaphoreHandle_t
  void *events_ = nullptr;     // QueueHandle_t (sensor task -> loop)
  void *task_ = nullptr;       // TaskHandle_t
};
