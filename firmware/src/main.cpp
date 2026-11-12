#include <Arduino.h>
#include <WiFi.h>
#include <time.h>

#include "config.h"
#include "pin_store.h"
#include "protocol.h"
#include "secrets.h"
#include "web_server.h"

PinStore pinStore;
Protocol protocol;

namespace {

uint32_t nextWifiAttempt = 0;
bool webStarted = false;

void driveRelay(bool active) {
  const int level = RELAY_ACTIVE_LOW ? (active ? LOW : HIGH) : (active ? HIGH : LOW);
  digitalWrite(RELAY_PIN, level);
}

bool connectWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.persistent(false);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("[wifi] connecting");
  const uint32_t started = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - started < WIFI_CONNECT_TIMEOUT_MS) {
    delay(250);
    Serial.print('.');
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("[wifi] connected %s rssi=%d\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
    return true;
  }
  Serial.println("[wifi] connect timeout; will retry");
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
    return true;
  }
  if (millis() < nextWifiAttempt) {
    return false;
  }
  Serial.println("[wifi] reconnecting");
  WiFi.reconnect();
  nextWifiAttempt = millis() + WIFI_RETRY_MS;
  return false;
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(100);
  Serial.println();

  // Safe boot: make the relay inactive before anything else can happen.
  pinMode(RELAY_PIN, OUTPUT);
  driveRelay(false);

  pinStore.begin();
  Serial.printf("Smart parcel box %s\n", BOX_ID);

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
  // Keep trying to reconnect, but never skip protocol.tick(): the actuation
  // cutoff must run even while Wi-Fi is down.
  ensureWiFi();
  if (!webStarted && WiFi.status() == WL_CONNECTED) {
    web_server_start();
    webStarted = true;
  }
  protocol.tick();
  delay(10);
}
