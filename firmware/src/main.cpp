// Headless image (reference): no keypad or LCD. The demo build is
// testbench_main.cpp, which is what the default env compiles.
#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <Wire.h>
#include <time.h>

#include "config.h"
#include "pin_store.h"
#include "protocol.h"
#include "secrets.h"
#include "sensors.h"
#include "web_server.h"

PinStore pinStore;
Protocol protocol;
Sensors sensors;

namespace {

uint32_t nextWifiAttempt = 0;
bool webStarted = false;
uint8_t wifiFailures = 0;

uint32_t nextTelemetryMs = 0;
bool doorKnown = false;
bool lastDoorOpen = false;
bool wasActuating = false;

void reportStatus(const char *event) {
  if (WiFi.status() != WL_CONNECTED) {
    return;
  }
  StaticJsonDocument<320> doc;
  doc["uptime_s"] = millis() / 1000;
  doc["rssi"] = WiFi.RSSI();
  doc["free_heap"] = ESP.getFreeHeap();
  doc["wifi_connected"] = true;
  doc["time_synced"] = time(nullptr) >= 1600000000;
  if (sensors.doorKnown()) {
    doc["door_open"] = sensors.doorOpen();
  }
  if (event != nullptr) {
    doc["event"] = event;
  }
  String body;
  serializeJson(doc, body);
  Serial.printf("[telemetry] %s -> %s\n", event != nullptr ? event : "status",
                protocol.postTelemetry(body) ? "ok" : "not delivered");
}

// One RGB light has to answer "what is the box doing" at a glance. The
// priority is link > actuation > PIN state; the sensor task handles alarm
// (red blink) and the boot self-test above all of it.
void updateLed() {
  const PinStatus status = pinStore.status();
  if (WiFi.status() != WL_CONNECTED) {
    sensors.setPinState(PinLedState::Offline);
  } else if (protocol.actuating()) {
    sensors.setPinState(PinLedState::Ok);
  } else if (status.locked_out) {
    sensors.setPinState(PinLedState::LockedOut);
  } else if (status.pin_active) {
    sensors.setPinState(PinLedState::IdleReady);
  } else if (status.used || status.expired) {
    sensors.setPinState(PinLedState::IdleSpent);
  } else {
    sensors.setPinState(PinLedState::IdleNoPin);
  }
}

void driveRelay(bool active) {
  const int level = RELAY_ACTIVE_LOW ? (active ? LOW : HIGH) : (active ? HIGH : LOW);
  digitalWrite(RELAY_PIN, level);
}

bool connectWiFi() {
  WiFi.persistent(false);
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false);  // modem sleep loses beacons on weak/cheap APs
  // Three reset-and-retry attempts: a stuck association (WL_IDLE_STATUS or
  // NO_AP_FOUND) needs the radio restarted, not another begin().
  const uint32_t per_attempt = WIFI_CONNECT_TIMEOUT_MS / 3;
  for (int attempt = 1; attempt <= 3; attempt++) {
    WiFi.disconnect(true, true);
    delay(300);
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    Serial.printf("[wifi] connecting (attempt %d/3)", attempt);
    const uint32_t started = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - started < per_attempt) {
      delay(250);
      Serial.print('.');
    }
    Serial.println();
    if (WiFi.status() == WL_CONNECTED) {
      Serial.printf("[wifi] connected %s rssi=%d (attempt %d)\n",
                    WiFi.localIP().toString().c_str(), WiFi.RSSI(), attempt);
      return true;
    }
    Serial.printf("[wifi] attempt %d failed status=%d\n", attempt,
                  static_cast<int>(WiFi.status()));
  }
  Serial.println("[wifi] connect failed; retrying in the loop");
  return false;
}

void syncTime() {
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");
  Serial.print("[sntp] waiting");
  const uint32_t started = millis();
  while (time(nullptr) < 1600000000 && millis() - started < SNTP_WAIT_MS) {
    delay(250);
    Serial.print('.');
  }
  Serial.println();
  if (time(nullptr) >= 1600000000) {
    Serial.printf("[sntp] synced epoch=%lu\n", static_cast<unsigned long>(time(nullptr)));
  } else {
    Serial.println("[sntp] unsynced; expiry disabled, single-use still enforced");
  }
}

bool ensureWiFi() {
  if (WiFi.status() == WL_CONNECTED) {
    wifiFailures = 0;
    return true;
  }
  if (millis() < nextWifiAttempt) {
    return false;
  }
  Serial.println("[wifi] reconnecting");
  if (wifiFailures < 6) {
    WiFi.reconnect();
  } else {
    // reconnect() alone can stay stuck after a beacon timeout; reset the radio.
    WiFi.disconnect(true, true);
    delay(300);
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    wifiFailures = 0;
  }
  wifiFailures++;
  nextWifiAttempt = millis() + WIFI_RETRY_MS;
  return false;
}

void onWifiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
  if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    Serial.printf("[wifi] disconnect reason=%u\n",
                  static_cast<unsigned>(info.wifi_sta_disconnected.reason));
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(100);
  Serial.println();

  // Safe boot: make the relay inactive before anything else can happen.
  pinMode(RELAY_PIN, OUTPUT);
  driveRelay(false);

#if BOARD_SENSORS
  // The sensor task starts before Wi-Fi: the lid and the theft alarm must work
  // even if the network never comes up.
  Wire.begin(BOARD_I2C_SDA, BOARD_I2C_SCL);
  sensors.begin();
  Serial.printf("[sensors] lid=GPIO%d imu=%s alarm=GPIO%d\n", BOARD_LDR_PIN,
                sensors.imuOk() ? "MPU6050 at 0x68" : "NOT FOUND", BOARD_ALARM_PIN);
#endif

  pinStore.begin();
  Serial.printf("Smart parcel box %s\n", BOX_ID);
  // Amber until the first successful poll: "no relay yet", not "ready".
  sensors.setPinState(PinLedState::Offline);
  WiFi.onEvent(onWifiEvent);

  if (connectWiFi()) {
    web_server_start();
    webStarted = true;
    syncTime();
  }

  protocol.begin(&pinStore);
  const PinStatus status = pinStore.status();
  Serial.printf("[ready] time_synced=%d pin_active=%d\n",
                status.time_synced, status.pin_active);
}

void loop() {
  // Report before the poll: a tamper event or a lid change should not wait for
  // a 20 s long-poll to return.
  if (sensors.takeTamperCause()) {
    Serial.println("[tamper] alarm raised");
    reportStatus("tamper");
  }
  if (sensors.doorKnown()) {
    if (!doorKnown) {
      doorKnown = true;
      lastDoorOpen = sensors.doorOpen();
      reportStatus(nullptr);
    } else if (sensors.doorOpen() != lastDoorOpen) {
      lastDoorOpen = sensors.doorOpen();
      reportStatus(lastDoorOpen ? "door_open" : "door_closed");
    }
  }

  // Keep trying to reconnect, but never skip protocol.tick(): the actuation
  // cutoff must run even while Wi-Fi is down.
  ensureWiFi();
  if (!webStarted && WiFi.status() == WL_CONNECTED) {
    web_server_start();
    webStarted = true;
  }
  protocol.tick();

  // The unlock that just started excuses the lid opening that follows it.
  const bool actuating = protocol.actuating();
  if (actuating && !wasActuating) {
    sensors.noteUnlock();
  }
  wasActuating = actuating;
  updateLed();

  if (millis() >= nextTelemetryMs) {
    nextTelemetryMs = millis() + 60000;
    reportStatus(nullptr);
  }
  delay(10);
}
