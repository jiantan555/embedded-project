#include "sensors.h"

#if BOARD_SENSORS

#include <Wire.h>
#include <math.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

#if BOARD_LDR_USE_PULLUP
#include <driver/adc.h>
#endif

namespace {

// LEDC channels. The S3 has eight; the PIN RGB takes three and a passive
// buzzer would take one. Nothing else in the firmware uses LEDC.
const uint8_t CH_PIN_R = 1, CH_PIN_G = 2, CH_PIN_B = 3;
#if BOARD_ALARM_PASSIVE
const uint8_t CH_BUZZ = 0;
#endif

// MPU6050 registers.
const uint8_t REG_SMPLRT_DIV = 0x19;
const uint8_t REG_CONFIG = 0x1A;
const uint8_t REG_GYRO_CONFIG = 0x1B;
const uint8_t REG_ACCEL_CONFIG = 0x1C;
const uint8_t REG_ACCEL_XOUT_H = 0x3B;
const uint8_t REG_PWR_MGMT_1 = 0x6B;
const uint8_t REG_WHO_AM_I = 0x75;

const float ACCEL_LSB_PER_G = 4096.0f;  // +-8 g
const uint32_t SAMPLE_PERIOD_MS = 20;   // 50 Hz
const uint32_t SHOCK_REFRACTORY_MS = 60;

int16_t be16(const uint8_t *p) {
  return static_cast<int16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

// Triangle fade between lo and hi. A fixed current per state would make the
// quiet states look alike; a slow fade reads as "idle", a fast one as
// "working". Nothing here is time-critical, it just runs in the 50 Hz task.
uint8_t breathe(uint32_t now, uint32_t period, uint8_t lo, uint8_t hi) {
  const uint32_t half = period / 2;
  if (half == 0 || hi <= lo) {
    return lo;
  }
  const uint32_t t = now % period;
  const uint32_t up = t < half ? t : period - t;
  return static_cast<uint8_t>(lo + (static_cast<uint32_t>(hi - lo) * up) / half);
}

}  // namespace

bool Sensors::begin() {
  i2c_mutex_ = xSemaphoreCreateMutex();
  // Sensor task priority 2 (the alarm must preempt the UI), web task 1, the
  // Arduino loop 1. Communication is this queue plus the I2C mutex.
  events_ = xQueueCreate(8, sizeof(Event));
  boot_ms_ = millis();

#if BOARD_LDR_USE_PULLUP
  // The ADC setup switches the pad to GPIO_MODE_DISABLE, which disconnects the
  // internal pull-up: gpio_set_pull_mode() only writes the pull bit, it does
  // not enable the input buffer. pinMode(INPUT_PULLUP) does both, so the
  // ~45 k resistor is really in circuit. adc1_get_raw() leaves the pad alone,
  // unlike analogRead() which re-runs pinMode(ANALOG) on every sample.
  adc1_config_width(ADC_WIDTH_BIT_12);
  adc1_config_channel_atten(ADC1_CHANNEL_0, ADC_ATTEN_DB_12);
  pinMode(BOARD_LDR_PIN, INPUT_PULLUP);
#else
  analogReadResolution(12);
  analogSetPinAttenuation(BOARD_LDR_PIN, ADC_11db);
#endif

  pinMode(BOARD_ALARM_PIN, OUTPUT);
  digitalWrite(BOARD_ALARM_PIN, LOW);
#if BOARD_ALARM_PASSIVE
  ledcSetup(CH_BUZZ, BOARD_ALARM_FREQ, 10);
  ledcAttachPin(BOARD_ALARM_PIN, CH_BUZZ);
  ledcWrite(CH_BUZZ, 0);
#endif

  const uint8_t led_pins[3] = {BOARD_PIN_LED_R, BOARD_PIN_LED_G, BOARD_PIN_LED_B};
  for (uint8_t i = 0; i < 3; i++) {
    ledcSetup(CH_PIN_R + i, 5000, 8);
    ledcAttachPin(led_pins[i], CH_PIN_R + i);
    ledcWrite(CH_PIN_R + i, 0);
  }
  pinMode(BOARD_FACE_LED_PIN, OUTPUT);
  digitalWrite(BOARD_FACE_LED_PIN, BOARD_FACE_LED_ACTIVE_LOW ? HIGH : LOW);

  // Probe the IMU. A missing MPU6050 is a degraded box, not a broken one:
  // the lid still works and theft detection simply stays off.
  uint8_t who = 0;
  if (imuRead(REG_WHO_AM_I, &who, 1) && who == 0x68) {
    imuWrite(REG_PWR_MGMT_1, 0x80);  // reset
    delay(100);
    imuWrite(REG_PWR_MGMT_1, 0x01);  // PLL on the X gyro
    imuWrite(REG_SMPLRT_DIV, 0x04);  // 200 Hz internal
    imuWrite(REG_CONFIG, 0x03);      // 44 Hz DLPF
    imuWrite(REG_GYRO_CONFIG, 0x08); // +-500 dps
    imuWrite(REG_ACCEL_CONFIG, 0x10);// +-8 g
    imu_ok_ = true;
  }

  // Take the first lid reading before the task starts so boot is not
  // mistaken for a lid-open transition.
  ldr_ema_ = static_cast<uint32_t>(readLdr());
  ldr_raw_ = static_cast<int>(ldr_ema_);
  // No unlock has happened yet: a lid opening after arming is forced entry
  // even in the first seconds after boot.
  unlock_ms_ = static_cast<uint32_t>(-static_cast<int32_t>(BOARD_TAMPER_GRACE_MS));

  xTaskCreatePinnedToCore(taskEntry, "sensors", 4096, this, 2,
                          reinterpret_cast<TaskHandle_t *>(&task_), 1);
  return true;
}

void Sensors::taskEntry(void *arg) {
  Sensors *self = static_cast<Sensors *>(arg);
  for (;;) {
    self->sample();
    vTaskDelay(pdMS_TO_TICKS(SAMPLE_PERIOD_MS));
  }
}

// ---------------------------------------------------------------- IMU ----

bool Sensors::imuRead(uint8_t reg, uint8_t *buf, uint8_t len) {
  Wire.beginTransmission(BOARD_IMU_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) {
    return false;
  }
  if (Wire.requestFrom(static_cast<uint8_t>(BOARD_IMU_ADDR), len) != len) {
    return false;
  }
  for (uint8_t i = 0; i < len; i++) {
    buf[i] = static_cast<uint8_t>(Wire.read());
  }
  return true;
}

bool Sensors::imuWrite(uint8_t reg, uint8_t value) {
  Wire.beginTransmission(BOARD_IMU_ADDR);
  Wire.write(reg);
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

void Sensors::captureBaseline() {
  const float norm = sqrtf(ax_ * ax_ + ay_ * ay_ + az_ * az_);
  if (norm < 0.5f) {
    baseline_ok_ = false;
    return;
  }
  bx_ = ax_ / norm;
  by_ = ay_ / norm;
  bz_ = az_ / norm;
  baseline_ok_ = true;
}

int Sensors::readLdr() {
#if BOARD_LDR_USE_PULLUP
  const int raw = static_cast<int>(adc1_get_raw(ADC1_CHANNEL_0));
  // Keep the input buffer and pull-up asserted; the ADC read does not restore
  // them if anything else reconfigures the pad.
  pinMode(BOARD_LDR_PIN, INPUT_PULLUP);
  return raw;
#else
  return analogRead(BOARD_LDR_PIN);
#endif
}

// ------------------------------------------------------------- sampling ---

void Sensors::sample() {
  const uint32_t now = millis();

  // ---- lid (LDR) ----
  const int raw = readLdr();
  ldr_raw_ = raw;
  ldr_ema_ = (ldr_ema_ * 3 + static_cast<uint32_t>(raw)) / 4;

  bool open = door_open_;
  if (BOARD_LDR_OPEN_IS_LOW) {
    // KY-018: dark (closed lid) = high raw, light (lid open) = low raw.
    if (!open && static_cast<int>(ldr_ema_) < BOARD_LDR_THRESHOLD) open = true;
    if (open && static_cast<int>(ldr_ema_) > BOARD_LDR_THRESHOLD + BOARD_LDR_HYSTERESIS) {
      open = false;
    }
  } else {
    if (!open && static_cast<int>(ldr_ema_) > BOARD_LDR_THRESHOLD) open = true;
    if (open && static_cast<int>(ldr_ema_) < BOARD_LDR_THRESHOLD - BOARD_LDR_HYSTERESIS) {
      open = false;
    }
  }

  if (!door_known_) {
    if (now - boot_ms_ > BOARD_LDR_KNOWN_MS) {
      door_known_ = true;
      door_open_ = open;
      if (!open) {
        closed_at_ = now;
      }
    }
  } else if (open != door_open_) {
    door_open_ = open;
    if (open) {
      // A lid opened while armed, with no recent unlock, is forced entry.
      if (BOARD_TAMPER_FORCED_OPEN && armed_ &&
          now - unlock_ms_ > BOARD_TAMPER_GRACE_MS) {
        trigger(0x04, now);
      }
      armed_ = false;
      closed_at_ = 0;
      tilt_start_ms_ = 0;
    } else {
      closed_at_ = now;
    }
    Event event;
    event.type = open ? Event::DoorOpened : Event::DoorClosed;
    event.ms = now;
    if (events_ != nullptr) {
      xQueueSend(static_cast<QueueHandle_t>(events_), &event, 0);
    }
  }

  // ---- theft detection ----
  if (imu_ok_) {
    uint8_t buf[14];
    bool have = false;
    if (i2cLock(40)) {
      have = imuRead(REG_ACCEL_XOUT_H, buf, 14);
      i2cUnlock();
    }
    if (have) {
      const float axr = be16(buf + 0) / ACCEL_LSB_PER_G;
      const float ayr = be16(buf + 2) / ACCEL_LSB_PER_G;
      const float azr = be16(buf + 4) / ACCEL_LSB_PER_G;
      const float raw_g = sqrtf(axr * axr + ayr * ayr + azr * azr);
      accel_g_ = raw_g;

      // Tilt is judged on the filtered vector; a single vibration spike must
      // not look like a rotation.
      ax_ = ax_ * 0.85f + axr * 0.15f;
      ay_ = ay_ * 0.85f + ayr * 0.15f;
      az_ = az_ * 0.85f + azr * 0.15f;
      const float norm = sqrtf(ax_ * ax_ + ay_ * ay_ + az_ * az_);
      if (baseline_ok_ && norm > 0.5f) {
        float dot = (ax_ * bx_ + ay_ * by_ + az_ * bz_) / norm;
        dot = dot < -1.0f ? -1.0f : (dot > 1.0f ? 1.0f : dot);
        tilt_deg_ = acosf(dot) * 57.29578f;
      } else {
        tilt_deg_ = 0;
      }

      // Arm only after the lid has been closed and quiet for a while.
      if (door_known_ && !door_open_) {
        if (closed_at_ && now - closed_at_ > BOARD_TAMPER_ARM_MS) {
          if (!armed_) {
            captureBaseline();
            armed_ = baseline_ok_;
            shock_count_ = 0;
            tilt_start_ms_ = 0;
          }
        }
      } else {
        armed_ = false;
      }

      if (armed_) {
        if (tilt_deg_ > BOARD_TAMPER_TILT_DEG) {
          if (tilt_start_ms_ == 0) {
            tilt_start_ms_ = now;
          } else if (now - tilt_start_ms_ > BOARD_TAMPER_TILT_MS) {
            trigger(0x01, now);
          }
        } else {
          tilt_start_ms_ = 0;
        }

        const float shock = fabsf(raw_g - 1.0f);
        if (shock > BOARD_TAMPER_SHOCK_G) {
          if (now - last_shock_ms_ > SHOCK_REFRACTORY_MS) {
            last_shock_ms_ = now;
            if (now - shock_window_ms_ > BOARD_TAMPER_SHOCK_WINDOW_MS) {
              shock_window_ms_ = now;
              shock_count_ = 0;
            }
            shock_count_++;
            if (shock_count_ >= BOARD_TAMPER_SHOCK_COUNT) {
              trigger(0x02, now);
            }
          }
        }
      }
    }
  }

  // ---- siren ----
  bool siren = false;
  if (test_until_ != 0 && static_cast<int32_t>(now - test_until_) < 0) {
    siren = true;
  } else if (test_until_ != 0) {
    test_until_ = 0;
  }
  if (!siren && alarm_ && now - alarm_start_ms_ < BOARD_ALARM_MAX_MS) {
    siren = ((now - alarm_start_ms_) % (BOARD_ALARM_ON_MS + BOARD_ALARM_OFF_MS)) <
            BOARD_ALARM_ON_MS;
  }
  if (siren != buzz_on_) {
#if BOARD_ALARM_PASSIVE
    ledcWriteTone(CH_BUZZ, siren ? BOARD_ALARM_FREQ : 0);
#else
    digitalWrite(BOARD_ALARM_PIN, siren ? HIGH : LOW);
#endif
    buzz_on_ = siren;
  }

  applyLeds(now);
}

void Sensors::trigger(uint8_t cause, uint32_t now) {
  const bool was_alarm = alarm_;
  if (!alarm_) {
    alarm_ = true;
    alarm_start_ms_ = now;
  }
  tamper_cause_ |= cause;
  if (!was_alarm) {
    Event event;
    event.type = Event::Tamper;
    event.cause = cause;
    event.ms = now;
    if (events_ != nullptr) {
      xQueueSend(static_cast<QueueHandle_t>(events_), &event, 0);
    }
  }
}

void Sensors::writeFaceLed(bool on) {
  const int level = BOARD_FACE_LED_ACTIVE_LOW ? (on ? LOW : HIGH) : (on ? HIGH : LOW);
  digitalWrite(BOARD_FACE_LED_PIN, level);
}

void Sensors::applyLeds(uint32_t now) {
  uint8_t pr = 0, pg = 0, pb = 0;
  bool face = false;

  // Boot wiring check: the PIN RGB cycles R, G, B, white and the face LED
  // blinks in step, so a miswired channel is obvious before anything else.
  if (selftest_start_ != 0) {
    const uint32_t elapsed = now - selftest_start_;
    if (elapsed < 1200) {
      static const uint8_t colors[4][3] = {{150, 0, 0}, {0, 150, 0}, {0, 0, 150}, {120, 120, 120}};
      const uint8_t c = static_cast<uint8_t>((elapsed / 300) % 4);
      ledcWrite(CH_PIN_R, colors[c][0]);
      ledcWrite(CH_PIN_G, colors[c][1]);
      ledcWrite(CH_PIN_B, colors[c][2]);
      writeFaceLed(c != 3);
      return;
    }
    selftest_start_ = 0;
  }

  const bool test = test_until_ != 0 && static_cast<int32_t>(now - test_until_) < 0;

  if (alarm_ || test) {
    if ((now / 250) & 1) {
      pr = 150;
      face = true;
    }
  } else {
    if (led_hold_until_ != 0 && static_cast<int32_t>(now - led_hold_until_) >= 0) {
      // The green/red outcome has had its 2.5 s; land on whatever the box is
      // doing now (menu state, live link, ...) instead of blacking out.
      pin_state_ = pending_pin_state_;
      pending_pin_state_ = static_cast<uint8_t>(PinLedState::Off);
      pin_digits_ = 0;
      led_hold_until_ = 0;
    }

    switch (static_cast<PinLedState>(pin_state_)) {
      case PinLedState::IdleNoPin:
        pr = pg = pb = breathe(now, 5000, 6, 22);  // very dim white: alive
        break;
      case PinLedState::IdleReady:
        pg = breathe(now, 4000, 12, 60);  // slow green: PIN waiting
        break;
      case PinLedState::IdleSpent:
        if ((now % 1200) < 600) {  // amber, half-second on/off
          pr = 140;
          pg = 70;
        }
        break;
      case PinLedState::Live:
        pr = pb = breathe(now, 2400, 25, 110);  // purple: polling relay
        break;
      case PinLedState::Offline:
        if ((now / 150) & 1) {  // amber fast: no Wi-Fi
          pr = 150;
          pg = 80;
        }
        break;
      case PinLedState::Typing:
        pb = static_cast<uint8_t>(30 + 18 * pin_digits_);
        break;
      case PinLedState::WaitFace:
        pg = pb = breathe(now, 1000, 20, 110);  // cyan pulse: camera starting
        break;
      case PinLedState::NoFace:
        if ((now / 220) & 1) {  // cyan fast: verdict missing, PIN kept
          pg = 80;
          pb = 120;
        }
        break;
      case PinLedState::Verify:
        pr = pg = pb = 90;  // white: checking the hash
        break;
      case PinLedState::Ok:
        pg = 120;  // green: accepted
        break;
      case PinLedState::Fail:
        pr = 130;  // red: rejected, attempts remain
        break;
      case PinLedState::LockedOut: {
        const uint32_t p = now % 1600;
        pr = (p < 180 || (p >= 360 && p < 540)) ? 140 : 0;  // double blink
        break;
      }
      default:
        break;
    }

    switch (static_cast<FaceLedState>(face_state_)) {
      case FaceLedState::Stale:
        face = (now % 1000) < 120;  // one short blink per second
        break;
      case FaceLedState::Base:
        face = true;
        break;
      case FaceLedState::Success: {
        const uint32_t since = now - face_success_ms_;
        face = since < 900 ? ((since / 150) % 2) == 0 : true;  // three flashes, then base
        break;
      }
      default:
        face = false;
        break;
    }
  }

  ledcWrite(CH_PIN_R, pr);
  ledcWrite(CH_PIN_G, pg);
  ledcWrite(CH_PIN_B, pb);
  writeFaceLed(face);
}

// --------------------------------------------------------------- API ------

void Sensors::noteUnlock() { unlock_ms_ = millis(); }

void Sensors::silenceAlarm() {
  alarm_ = false;
  test_until_ = 0;
  tamper_cause_ = 0;
#if BOARD_ALARM_PASSIVE
  ledcWriteTone(CH_BUZZ, 0);
#else
  digitalWrite(BOARD_ALARM_PIN, LOW);
#endif
  buzz_on_ = false;
  Event event;
  event.type = Event::AlarmSilenced;
  event.ms = millis();
  if (events_ != nullptr) {
    xQueueSend(static_cast<QueueHandle_t>(events_), &event, 0);
  }
}

uint8_t Sensors::takeTamperCause() {
  const uint8_t cause = tamper_cause_;
  tamper_cause_ = 0;
  return cause;
}

bool Sensors::pollEvent(Event &event) {
  if (events_ == nullptr) {
    return false;
  }
  return xQueueReceive(static_cast<QueueHandle_t>(events_), &event, 0) == pdTRUE;
}

void Sensors::setPinState(PinLedState state) {
  const uint32_t now = millis();
  const bool outcome = state == PinLedState::Ok || state == PinLedState::Fail;
  // A new PIN session or an outcome must interrupt what is on screen at once.
  // Idle/link states only say what is true when nothing urgent is happening.
  const bool foreground = outcome || state == PinLedState::LockedOut ||
                          state == PinLedState::Typing || state == PinLedState::WaitFace ||
                          state == PinLedState::NoFace || state == PinLedState::Verify;

  if (state == PinLedState::Off || state == PinLedState::IdleNoPin) {
    pin_digits_ = 0;
  }

  if (outcome) {
    pin_state_ = static_cast<uint8_t>(state);
    led_hold_until_ = now + 2500;
    pending_pin_state_ = static_cast<uint8_t>(PinLedState::Off);
    return;
  }

  // showMenu() runs right after a verify; do not cut the green/red result
  // short. Remember the background state and apply it when the hold expires.
  if (!foreground && led_hold_until_ != 0 &&
      static_cast<int32_t>(now - led_hold_until_) < 0) {
    pending_pin_state_ = static_cast<uint8_t>(state);
    return;
  }

  pin_state_ = static_cast<uint8_t>(state);
  if (foreground) {
    led_hold_until_ = 0;
    pending_pin_state_ = static_cast<uint8_t>(PinLedState::Off);
  }
}

void Sensors::setPinDigits(uint8_t count) {
  pin_digits_ = count > 6 ? 6 : count;
}

void Sensors::setFaceState(FaceLedState state) {
  face_state_ = static_cast<uint8_t>(state);
  if (state == FaceLedState::Success) {
    face_success_ms_ = millis();
  }
}

void Sensors::ledSelfTest() {
  // Non-blocking: the sensor task animates it, so it cannot be overwritten by
  // the state LEDs mid-sequence.
  selftest_start_ = millis();
}

void Sensors::alarmSelfTest(uint16_t ms) {
  test_until_ = millis() + ms;
}

// ---------------------------------------------------------- I2C mutex -----

bool Sensors::i2cLock(uint32_t timeout_ms) {
  if (i2c_mutex_ == nullptr) {
    return true;
  }
  return xSemaphoreTake(static_cast<SemaphoreHandle_t>(i2c_mutex_),
                        pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

void Sensors::i2cUnlock() {
  if (i2c_mutex_ != nullptr) {
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(i2c_mutex_));
  }
}

#else  // BOARD_SENSORS

// The classic ESP32 build has no free pins for this suite: the calls stay
// linked so main.cpp compiles, but nothing is driven.
bool Sensors::begin() { return false; }
void Sensors::taskEntry(void *) {}
void Sensors::noteUnlock() {}
void Sensors::silenceAlarm() {}
uint8_t Sensors::takeTamperCause() { return 0; }
bool Sensors::pollEvent(Event &) { return false; }
void Sensors::setPinState(PinLedState) {}
void Sensors::setPinDigits(uint8_t) {}
void Sensors::setFaceState(FaceLedState) {}
void Sensors::ledSelfTest() {}
void Sensors::alarmSelfTest(uint16_t) {}
bool Sensors::i2cLock(uint32_t) { return true; }
void Sensors::i2cUnlock() {}

#endif  // BOARD_SENSORS
