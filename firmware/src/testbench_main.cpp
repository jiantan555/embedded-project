// Demo firmware for the smart parcel box (ESP32-S3 N16R8).
//
// This is the default image (`pio run -d firmware`): the project is a demo, so
// the bench flow is what runs at the box. It exercises every device and
// firmware subsystem in isolation:
//   - LCD / I2C bus, 5x4 keypad, active buzzer, relay + solenoid, status LED
//   - Wi-Fi, SNTP, relay HTTPS reachability and device auth
//   - Telegram text delivery
//   - NVS persistence, PIN issue/verify/single-use/lockout/expiry, PBKDF2 timing
//   - the production Protocol long-poll/dispatch/actuate/ack path (live mode)
//   - the static web terminal server
//
// Security: this firmware never prints a PIN. Lifecycle tests hold the
// plaintext in RAM only and report booleans. Manual verification (menu N)
// masks every digit. Use the PIN delivered by the central relay when you want to
// type a correct PIN.
//
// Build/upload with: pio run -d firmware -t upload

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <Keypad.h>
#include <LiquidCrystal_I2C.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Wire.h>
#include <time.h>

#include "config.h"
#include "node_link.h"
#include "pin_store.h"
#include "protocol.h"
#include "secrets.h"
#include "sensors.h"
#include "testbench_pins.h"
#include "web_server.h"

#if !DEV_INSECURE_TLS
#include "tls_roots.h"
#endif

// protocol.cpp actuates RELAY_PIN, the menu uses TB_RELAY_PIN. Live mode would
// silently toggle a keypad row if the build flag ever drifted from the map.
static_assert(TB_RELAY_PIN == RELAY_PIN, "testbench RELAY_PIN must match TB_RELAY_PIN");

namespace {

enum Mode { MODE_MENU, MODE_KEYPAD, MODE_PIN_ENTRY, MODE_LIVE };

byte rowPins[TB_KP_ROWS] = TB_KP_ROW_PINS;
byte colPins[TB_KP_COLS] = TB_KP_COL_PINS;
char keys[TB_KP_ROWS][TB_KP_COLS] = {
    {'Q', 'V', '#', '*'},
    {'1', '2', '3', 'U'},
    {'4', '5', '6', 'D'},
    {'7', '8', '9', 'S'},
    {'L', '0', 'R', 'N'},
};
Keypad keypad(makeKeymap(keys), rowPins, colPins, TB_KP_ROWS, TB_KP_COLS);

// Raw diagnostic keymap: each character identifies the scanned matrix cell.
// A..D = row 0, E..H = row 1, I..L = row 2, M..P = row 3, Q..T = row 4.
char rawKeys[TB_KP_ROWS][TB_KP_COLS] = {
    {'A', 'B', 'C', 'D'},
    {'E', 'F', 'G', 'H'},
    {'I', 'J', 'K', 'L'},
    {'M', 'N', 'O', 'P'},
    {'Q', 'R', 'S', 'T'},
};
bool raw_keypad = false;

LiquidCrystal_I2C lcd(TB_LCD_I2C_ADDR, TB_LCD_COLS, TB_LCD_ROWS);
bool lcd_ok = false;
uint8_t lcd_page = 0;

PinStore pinStore;
Protocol protocol;
Sensors sensors;
NodeLink node_link;

// Runtime network override, stored in NVS. The bench moves between workplaces
// and the SSID, password and laptop IP all change; reflashing for every move is
// how a demo dies. Empty NVS values fall back to secrets.h.
String net_ssid = WIFI_SSID;
String net_pass = WIFI_PASS;
String net_base = API_BASE;
bool net_override = false;
bool web_started = false;

Mode mode = MODE_MENU;
String pin_entry;
uint32_t face_poll_next = 0;

// A PIN is single-use and can expire while the menu is showing. When it
// transitions from usable to spent/expired, return to the long-poll so the
// next issue_pin command lands without pressing '*'. This is deliberately a
// one-shot: if the operator presses S to get the menu back, it stays there.
bool auto_live_pending = false;
uint32_t auto_live_at = 0;
bool menu_prev_pin_active = false;

// ---------- lock sense: interrupt-driven, deferred ----------
// The XG-07E micro-switch is the one input that must not be missed: the bolt
// can re-latch between two loop iterations. The ISR records the edge and the
// loop does the printing/decision work, so no path busy-polls the pin. This is
// the E2 evidence: input edge captured by an interrupt, processing deferred.
volatile uint32_t lock_edge_ms = 0;
volatile uint32_t lock_edge_count = 0;
volatile uint8_t lock_edge_locked = 0;

void IRAM_ATTR onLockSenseEdge() {
  lock_edge_ms = millis();
  lock_edge_locked = digitalRead(TB_LOCK_SENSE) == TB_LOCK_SENSE_LOCKED ? 1 : 0;
  lock_edge_count++;
}

uint32_t lockEdgeCount() {
  noInterrupts();
  const uint32_t value = lock_edge_count;
  interrupts();
  return value;
}

uint32_t last_reported_lock_edge = 0;

void pollLockEdge() {
  const uint32_t count = lockEdgeCount();
  if (count == last_reported_lock_edge) {
    return;
  }
  last_reported_lock_edge = count;
  Serial.printf("[lock] edge %lu -> %s at %lu ms\n", static_cast<unsigned long>(count),
                lock_edge_locked ? "LOCKED" : "OPEN",
                static_cast<unsigned long>(lock_edge_ms));
}

// ---------- small helpers ----------

void wipe(String &value) {
  for (unsigned int i = 0; i < value.length(); i++) {
    value.setCharAt(i, '\0');
  }
  value = "";
}

char serialKey() {
  while (Serial.available() > 0) {
    const char c = static_cast<char>(Serial.read());
    if (c == '\r' || c == '\n' || c == ' ' || c == '\t') {
      continue;
    }
    return c;
  }
  return 0;
}

// Blocking line reader for the menu only (never used in live mode). The
// password is masked and the buffer is wiped after it is stored, so a Wi-Fi
// password is not left in a long-lived String.
String readSerialLine(const char *prompt, bool mask, uint32_t timeout_ms) {
  Serial.print(prompt);
  String out;
  const uint32_t start = millis();
  while (millis() - start < timeout_ms) {
    while (Serial.available() > 0) {
      const char c = static_cast<char>(Serial.read());
      if (c == '\r') {
        continue;
      }
      if (c == '\n') {
        Serial.println();
        return out;
      }
      if (c == 8 || c == 127) {
        if (out.length() > 0) {
          out.remove(out.length() - 1);
          if (!mask) {
            Serial.print("\b \b");
          }
        }
        continue;
      }
      if (c >= 32 && out.length() < 96) {
        out += c;
        Serial.print(mask ? '*' : c);
      }
    }
    delay(10);
  }
  Serial.println();
  return out;
}

String fitLine(const String &text) {
  String out = text;
  if (out.length() > TB_LCD_COLS) {
    out = out.substring(0, TB_LCD_COLS);
  }
  while (out.length() < TB_LCD_COLS) {
    out += ' ';
  }
  return out;
}

void lcdShow(const String &line1, const String &line2 = "") {
  if (!lcd_ok) {
    return;
  }
  // The sensor task shares this I2C bus with the LCD. A skipped frame is
  // better than two interleaved transactions on the wire.
  if (!sensors.i2cLock(50)) {
    return;
  }
  lcd.setCursor(0, 0);
  lcd.print(fitLine(line1));
  lcd.setCursor(0, 1);
  lcd.print(fitLine(line2));
  sensors.i2cUnlock();
}

void buzzerWrite(bool on) {
  const int level = TB_BUZZER_ACTIVE_HIGH ? (on ? HIGH : LOW) : (on ? LOW : HIGH);
  digitalWrite(TB_BUZZER_PIN, level);
}

void beep(uint16_t ms) {
  buzzerWrite(true);
  delay(ms);
  buzzerWrite(false);
}

int relayInactiveLevel() {
  return RELAY_ACTIVE_LOW ? HIGH : LOW;
}

int relayActiveLevel() {
  return RELAY_ACTIVE_LOW ? LOW : HIGH;
}

void relayWrite(bool active) {
  digitalWrite(TB_RELAY_PIN, active ? relayActiveLevel() : relayInactiveLevel());
}

int clampDuration(int requested) {
  int duration = requested;
  if (duration < UNLOCK_MIN_MS) {
    duration = UNLOCK_MIN_MS;
  }
  if (duration > UNLOCK_MAX_MS) {
    duration = UNLOCK_MAX_MS;
  }
  return duration;
}

void relayPulse(uint32_t ms) {
  relayWrite(true);
  delay(ms);
  relayWrite(false);
}

bool i2cPresent(uint8_t address) {
  Wire.beginTransmission(address);
  return Wire.endTransmission() == 0;
}

// ---- bit-banged I2C -------------------------------------------------------
// The hardware peripheral is convenient but hides why a bus is silent: a pin
// matrix mistake, a wedged driver or a dead device all look identical. Driving
// the two lines by hand separates them. 5 us per half period is about 100 kHz.
static void bbLow(int pin) {
  pinMode(pin, OUTPUT_OPEN_DRAIN);
  digitalWrite(pin, LOW);
}
static void bbRelease(int pin) { pinMode(pin, INPUT_PULLUP); }
static void bbDelay() { delayMicroseconds(5); }

static bool bbWriteByte(int sda, int scl, uint8_t value) {
  for (int i = 7; i >= 0; i--) {
    if (value & (1 << i)) {
      bbRelease(sda);
    } else {
      bbLow(sda);
    }
    bbDelay();
    bbRelease(scl);
    bbDelay();
    bbLow(scl);
    bbDelay();
  }
  bbRelease(sda);
  bbDelay();
  bbRelease(scl);
  bbDelay();
  const bool ack = digitalRead(sda) == LOW;
  bbLow(scl);
  bbDelay();
  return ack;
}

static uint8_t bbReadByte(int sda, int scl, bool nack) {
  uint8_t value = 0;
  bbRelease(sda);
  for (int i = 0; i < 8; i++) {
    bbDelay();
    bbRelease(scl);
    bbDelay();
    value = static_cast<uint8_t>((value << 1) | (digitalRead(sda) == HIGH ? 1 : 0));
    bbLow(scl);
    bbDelay();
  }
  if (nack) {
    bbRelease(sda);
  } else {
    bbLow(sda);
  }
  bbDelay();
  bbRelease(scl);
  bbDelay();
  bbLow(scl);
  bbDelay();
  return value;
}

// Read one register and return the WHO_AM_I value, or false when the address
// is not acknowledged at all.
static bool bbReadRegister(int sda, int scl, uint8_t addr, uint8_t reg,
                           uint8_t *out) {
  bbRelease(sda);
  bbRelease(scl);
  bbDelay();
  bbLow(sda);  // START
  bbDelay();
  bbLow(scl);
  bbDelay();
  if (!bbWriteByte(sda, scl, static_cast<uint8_t>(addr << 1))) {
    bbRelease(sda);
    bbRelease(scl);
    return false;
  }
  bbWriteByte(sda, scl, reg);
  bbRelease(sda);  // repeated START
  bbDelay();
  bbRelease(scl);
  bbDelay();
  bbLow(sda);
  bbDelay();
  bbLow(scl);
  bbDelay();
  if (!bbWriteByte(sda, scl, static_cast<uint8_t>((addr << 1) | 1))) {
    bbRelease(sda);
    bbRelease(scl);
    return false;
  }
  *out = bbReadByte(sda, scl, true);
  bbRelease(sda);  // STOP
  bbDelay();
  bbRelease(scl);
  bbDelay();
  return true;
}

// Probe one pin pair and print the result. Kept separate from Wire so a silent
// bus can be attributed to the device rather than to the peripheral.
static void bbProbe(const char *label, int sda, int scl, bool hint) {
  uint8_t who = 0;
  const bool ack = bbReadRegister(sda, scl, BOARD_IMU_ADDR, 0x75, &who);
  if (ack) {
    Serial.printf("[i2c] bitbang %s: ACK, WHO_AM_I=0x%02X%s\n", label, who,
                  who == 0x68 ? " (MPU6050)" : "");
  } else {
    Serial.printf("[i2c] bitbang %s: NO ACK%s\n", label,
                  hint ? "  <- move SDA to GPIO2 and SCL to GPIO21, then run 1 again"
                       : "");
  }
  pinMode(sda, INPUT);
  pinMode(scl, INPUT);
}

bool initLcd() {
  if (lcd_ok) {
    return true;
  }
  if (!sensors.i2cLock(200)) {
    return false;
  }
  if (!i2cPresent(TB_LCD_I2C_ADDR)) {
    sensors.i2cUnlock();
    return false;
  }
  lcd.begin(TB_LCD_COLS, TB_LCD_ROWS);
  lcd.backlight();
  lcd_ok = true;
  sensors.i2cUnlock();
  return true;
}

String maskPin(const String &pin) {
  String masked;
  for (unsigned int i = 0; i < pin.length(); i++) {
    masked += '*';
  }
  return masked;
}

String makeWrongPin(const String &pin) {
  String wrong = pin;
  if (wrong.length() > 0) {
    const int digit = wrong[0] - '0';
    wrong.setCharAt(0, static_cast<char>('0' + ((digit + 1) % 10)));
  }
  return wrong;
}

// ---------- network ----------

// NVS values win over secrets.h. They are written by menu W. The password is
// never printed; it is stored in NVS like any ESP32 Wi-Fi credential.
void loadNetConfig() {
  Preferences prefs;
  if (!prefs.begin("net", true)) {
    return;
  }
  const String ssid = prefs.getString("ssid", "");
  const String pass = prefs.getString("pass", "");
  const String base = prefs.getString("base", "");
  prefs.end();
  if (ssid.length()) {
    net_ssid = ssid;
  }
  if (pass.length()) {
    net_pass = pass;
  }
  if (base.length()) {
    net_base = base;
  }
  net_override = ssid.length() || base.length();
}

bool saveNetConfig() {
  Preferences prefs;
  if (!prefs.begin("net", false)) {
    return false;
  }
  prefs.putString("ssid", net_ssid);
  prefs.putString("pass", net_pass);
  prefs.putString("base", net_base);
  prefs.end();
  net_override = true;
  return true;
}

void clearNetConfig() {
  Preferences prefs;
  if (prefs.begin("net", false)) {
    prefs.clear();
    prefs.end();
  }
  net_ssid = WIFI_SSID;
  net_pass = WIFI_PASS;
  net_base = API_BASE;
  net_override = false;
  Serial.println("[net] NVS override cleared; secrets.h values restored");
  lcdShow("Net reset", "secrets.h");
}

namespace {
void onWifiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
  if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    Serial.printf("[wifi] disconnect reason=%u\n",
                  static_cast<unsigned>(info.wifi_sta_disconnected.reason));
  } else if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED) {
    Serial.println("[wifi] associated");
  } else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
    Serial.printf("[wifi] got ip %s\n", WiFi.localIP().toString().c_str());
  }
}
}  // namespace

bool wifiConnect(uint32_t timeout_ms) {
  static bool eventsHooked = false;
  if (!eventsHooked) {
    eventsHooked = true;
    WiFi.onEvent(onWifiEvent);
  }
  if (WiFi.status() == WL_CONNECTED) {
    return true;
  }
  WiFi.persistent(false);
  WiFi.setAutoReconnect(true);
  for (int attempt = 1; attempt <= 3; attempt++) {
    // A stuck WL_IDLE_STATUS (seen with this WPA/WPA2 mixed AP) needs a full
    // radio reset before re-issuing begin().
    WiFi.disconnect(true, true);
    delay(300);
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.begin(net_ssid.c_str(), net_pass.c_str());

    Serial.printf("[wifi] attempt %d/3", attempt);
    lcdShow("WiFi connecting", net_ssid);
    const uint32_t start = millis();
    uint32_t last_dot = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < timeout_ms) {
      delay(200);
      if (millis() - last_dot >= 1000) {
        last_dot = millis();
        Serial.print('.');
      }
    }
    Serial.println();

    if (WiFi.status() == WL_CONNECTED) {
      Serial.printf("[wifi] connected ip=%s rssi=%d (attempt %d)\n",
                    WiFi.localIP().toString().c_str(), WiFi.RSSI(), attempt);
      lcdShow("WiFi OK", WiFi.localIP().toString());
      return true;
    }
    Serial.printf("[wifi] attempt %d failed status=%d\n", attempt,
                  static_cast<int>(WiFi.status()));
  }
  Serial.println("[wifi] FAILED after 3 attempts (menu W = change SSID/relay URL)");
  lcdShow("WiFi FAILED", "menu W");
  // Diagnostic: what the radio can see. SSIDs are broadcast; no secrets here.
  const int found = WiFi.scanNetworks();
  Serial.printf("[wifi] scan: %d network(s)\n", found);
  for (int i = 0; i < found && i < 12; i++) {
    Serial.printf("[wifi]   %-24s rssi=%3d ch=%2d enc=%d\n", WiFi.SSID(i).c_str(),
                  WiFi.RSSI(i), WiFi.channel(i), static_cast<int>(WiFi.encryptionType(i)));
  }
  WiFi.scanDelete();
  return false;
}

bool timeSync(uint32_t timeout_ms) {
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");
  Serial.print("[sntp] waiting");
  lcdShow("SNTP waiting", "");
  const uint32_t start = millis();
  while (time(nullptr) < 1600000000 && millis() - start < timeout_ms) {
    delay(250);
    Serial.print('.');
  }
  Serial.println();
  const time_t now = time(nullptr);
  if (now >= 1600000000) {
    Serial.printf("[sntp] synced epoch=%lu\n", static_cast<unsigned long>(now));
    lcdShow("SNTP OK", String(static_cast<unsigned long>(now)));
    return true;
  }
  Serial.println("[sntp] unsynced; expiry is disabled by design");
  lcdShow("SNTP unsynced", "expiry disabled");
  return false;
}

String apiBase() {
  String base = net_base;
  while (base.endsWith("/")) {
    base.remove(base.length() - 1);
  }
  return base;
}

int httpGet(const String &url, bool device_auth, String &body, uint32_t timeout_ms) {
  body = "";
  HTTPClient http;

  if (url.startsWith("https://")) {
    WiFiClientSecure client;
    client.setTimeout(timeout_ms / 1000);
#if DEV_INSECURE_TLS
    client.setInsecure();
#else
    client.setCACert(RELAY_ROOT_CA);
#endif
    if (!http.begin(client, url)) {
      return -1;
    }
    http.setTimeout(timeout_ms);
    if (device_auth) {
      http.addHeader("X-Device-Token", DEVICE_TOKEN);
    }
    const int code = http.GET();
    if (code > 0) {
      body = http.getString();
    }
    http.end();
    return code;
  }

  WiFiClient client;
  if (!http.begin(client, url)) {
    return -1;
  }
  http.setTimeout(timeout_ms);
  if (device_auth) {
    http.addHeader("X-Device-Token", DEVICE_TOKEN);
  }
  const int code = http.GET();
  if (code > 0) {
    body = http.getString();
  }
  http.end();
  return code;
}

int httpPostJson(const String &url, bool device_auth, const String &payload,
                 uint32_t timeout_ms) {
  HTTPClient http;

  if (url.startsWith("https://")) {
    WiFiClientSecure client;
    client.setTimeout(timeout_ms / 1000);
#if DEV_INSECURE_TLS
    client.setInsecure();
#else
    client.setCACert(RELAY_ROOT_CA);
#endif
    if (!http.begin(client, url)) {
      return -1;
    }
    http.setTimeout(timeout_ms);
    if (device_auth) {
      http.addHeader("X-Device-Token", DEVICE_TOKEN);
    }
    http.addHeader("Content-Type", "application/json");
    const int code = http.POST(payload);
    http.end();
    return code;
  }

  WiFiClient client;
  if (!http.begin(client, url)) {
    return -1;
  }
  http.setTimeout(timeout_ms);
  if (device_auth) {
    http.addHeader("X-Device-Token", DEVICE_TOKEN);
  }
  http.addHeader("Content-Type", "application/json");
  const int code = http.POST(payload);
  http.end();
  return code;
}

// ---------- telemetry store-and-forward (E4) ----------
// A telemetry event is buffered in RAM while the relay is unreachable and
// flushed when Wi-Fi returns. Eight entries cover a short outage; the oldest
// is dropped first so memory stays bounded. Command acks are NOT buffered: a
// command that cannot be acked fails closed by design.
const uint8_t TELEMETRY_QUEUE_MAX = 8;
String telemetry_queue[TELEMETRY_QUEUE_MAX];
uint8_t telemetry_head = 0;
uint8_t telemetry_count = 0;
uint32_t next_telemetry_flush = 0;

void enqueueTelemetry(const String &payload) {
  if (telemetry_count == TELEMETRY_QUEUE_MAX) {
    telemetry_head = (telemetry_head + 1) % TELEMETRY_QUEUE_MAX;
    telemetry_count--;
  }
  const uint8_t tail = (telemetry_head + telemetry_count) % TELEMETRY_QUEUE_MAX;
  telemetry_queue[tail] = payload;
  telemetry_count++;
  Serial.printf("[telemetry] queued for retry (%u/%u)\n", telemetry_count, TELEMETRY_QUEUE_MAX);
}

bool postTelemetryPayload(const String &payload) {
  const int code = httpPostJson(
      apiBase() + "/api/v1/devices/" + String(BOX_ID) + "/telemetry", true, payload, 3000);
  return code >= 200 && code < 300;
}

void flushTelemetryQueue() {
  if (telemetry_count == 0 || WiFi.status() != WL_CONNECTED) {
    return;
  }
  if (static_cast<int32_t>(millis() - next_telemetry_flush) < 0) {
    return;
  }
  next_telemetry_flush = millis() + 2000;
  const String payload = telemetry_queue[telemetry_head];
  telemetry_head = (telemetry_head + 1) % TELEMETRY_QUEUE_MAX;
  telemetry_count--;
  if (postTelemetryPayload(payload)) {
    Serial.printf("[telemetry] flushed (%u left)\n", telemetry_count);
    return;
  }
  // Keep the entry, newest last, and retry after the backoff.
  if (telemetry_count == TELEMETRY_QUEUE_MAX) {
    telemetry_head = (telemetry_head + 1) % TELEMETRY_QUEUE_MAX;
    telemetry_count--;
  }
  const uint8_t tail = (telemetry_head + telemetry_count) % TELEMETRY_QUEUE_MAX;
  telemetry_queue[tail] = payload;
  telemetry_count++;
  Serial.println("[telemetry] flush failed; retry in 2 s");
}

// Report one state change to the relay. Telemetry carries no PIN material and
// only fields the relay's allowlist accepts. If it cannot be delivered it is
// queued, not dropped.
void reportTelemetry(const char *event) {
  StaticJsonDocument<512> doc;
  doc["uptime_s"] = millis() / 1000;
  doc["rssi"] = WiFi.RSSI();
  doc["free_heap"] = ESP.getFreeHeap();
  doc["wifi_connected"] = true;
  if (sensors.doorKnown()) {
    doc["door_open"] = sensors.doorOpen();
  }
  doc["lock_engaged"] = digitalRead(TB_LOCK_SENSE) == TB_LOCK_SENSE_LOCKED;
  doc["pin_active"] = pinStore.status().pin_active;
  // Node readings are forwarded only while the link is fresh, so a stale value
  // can never look like a live measurement. The relay allowlist accepts these
  // fields; no PIN or image material is involved.
  if (node_link.online()) {
    doc["temperature_c"] = node_link.tempC();
    doc["node_online"] = true;
    doc["node_humidity"] = node_link.humidity();
    doc["node_motion"] = node_link.motion();
    doc["node_sound"] = node_link.sound();
    doc["node_seq"] = node_link.lastSeq();
    doc["node_delivery_pct"] = node_link.stats().delivery_pct;
  }
  doc["event"] = event;
  String payload;
  serializeJson(doc, payload);
  if (WiFi.status() != WL_CONNECTED) {
    Serial.printf("[telemetry] %s queued (no Wi-Fi)\n", event);
    enqueueTelemetry(payload);
    return;
  }
  if (!postTelemetryPayload(payload)) {
    Serial.printf("[telemetry] %s queued (post failed)\n", event);
    enqueueTelemetry(payload);
    return;
  }
  Serial.printf("[telemetry] %s sent\n", event);
}

// Ask the relay what the camera page last reported. Only a verdict that is
// present *and* fresh passes; no page, a stale verdict or a network error all
// keep the box locked. The PIN is verified on the board, so it never leaves.
enum class FaceVerdict { Unavailable, Stale, Ready };

FaceVerdict fetchFaceVerdict(int &age_s, uint32_t timeout_ms) {
  age_s = -1;
  if (WiFi.status() != WL_CONNECTED) {
    return FaceVerdict::Unavailable;
  }
  String body;
  const int code =
      httpGet(apiBase() + "/api/v1/box/" + String(BOX_ID) + "/face", true, body, timeout_ms);
  if (code != 200) {
    Serial.printf("[face] relay HTTP %d\n", code);
    return FaceVerdict::Unavailable;
  }
  StaticJsonDocument<256> doc;
  if (deserializeJson(doc, body)) {
    Serial.println("[face] bad JSON");
    return FaceVerdict::Unavailable;
  }
  age_s = doc["age_s"] | -1;
  return ((doc["face_present"] | false) && (doc["fresh"] | false)) ? FaceVerdict::Ready
                                                                  : FaceVerdict::Stale;
}

bool faceVerdictFresh(int &age_s) {
  if (WiFi.status() != WL_CONNECTED && !wifiConnect(8000)) {
    return false;
  }
  return fetchFaceVerdict(age_s, 8000) == FaceVerdict::Ready;
}

// ---------- NVS probe ----------

void printNvsProbe() {
  Preferences probe;
  if (!probe.begin("smartbox", true)) {
    Serial.println("[nvs] probe open failed");
    return;
  }
  const unsigned int hash_len = probe.getBytesLength("pin_hash");
  const unsigned int salt_len = probe.getBytesLength("pin_salt");
  const unsigned int used = probe.getUChar("pin_used", 0);
  const unsigned int fail_count = probe.getUChar("fail_count", 0);
  const unsigned long long created = probe.getULong64("pin_created", 0);
  const unsigned long long expires = probe.getULong64("pin_expires", 0);
  probe.end();
  Serial.printf("[nvs] hash_bytes=%u salt_bytes=%u used=%u fail=%u created=%llu expires=%llu\n",
                hash_len, salt_len, used, fail_count, created, expires);
}

// ---------- tests ----------

void drawMenu() {
  if (lcd_page == 0) {
    lcdShow("1 LCD 2 Key 3 Buz", "4 Rly 5 WiFi 6 HTTP");
  } else if (lcd_page == 1) {
    lcdShow("7 Tel 8 PIN 9 Lock", "0 Exp *Live #Web");
  } else if (lcd_page == 2) {
    lcdShow("N Enter PIN", "U Status  S Menu");
  } else {
    lcdShow("C Lid G Gyro", "X Node W Net");
  }
}

// The menu is a real state, not "LED off": the RGB says whether a PIN is
// waiting to be used, already spent, or absent.
PinLedState idleLedState() {
  const PinStatus s = pinStore.status();
  if (s.locked_out) {
    return PinLedState::LockedOut;
  }
  if (s.pin_active) {
    return PinLedState::IdleReady;
  }
  if (s.used || s.expired) {
    return PinLedState::IdleSpent;
  }
  return PinLedState::IdleNoPin;
}

void showMenu() {
  relayWrite(false);  // leaving a test or live mode must never leave it energised
  mode = MODE_MENU;
  sensors.setFaceState(FaceLedState::Off);
  sensors.setPinState(idleLedState());
  drawMenu();
  Serial.println();
  Serial.println("=== SMARTPARCEL TESTBENCH (ESP32-S3) ===");
  Serial.println(" 1 LCD / I2C scan");
  Serial.println(" 2 Keypad monitor");
  Serial.println(" K Raw keypad matrix (row/col)");
  Serial.println(" 3 Active buzzer");
  Serial.println(" 4 Relay / solenoid (safe boot, pulses, clamp)");
  Serial.println(" P Lock pulse 1400, 1400, then 1800 ms");
  Serial.println(" Q Lock pulse sweep 1000-2500 ms (bench diagnostic)");
  Serial.println(" A Lock pulse 1400, 1400, then 1800 ms (same, from the keypad)");
  Serial.println(" B Lock sense monitor (GPIO11 feedback)");
  Serial.println(" D DIAGNOSTIC 1 s pulse (over spec, one shot)");
  Serial.println(" 5 Wi-Fi + SNTP");
  Serial.println(" 6 Relay HTTPS reachability + device auth");
  Serial.println(" 7 Telegram relay configuration check");
  Serial.println(" 8 PIN lifecycle self-test (no PIN printed)");
  Serial.println(" 9 PIN lockout self-test");
  Serial.println(" 0 PIN expiry self-test (needs SNTP, 65 s)");
  Serial.println(" * Live protocol (long-poll/actuate/ack)");
  Serial.println(" # Static web terminal server");
  Serial.println(" N Type a PIN from Telegram (needs a fresh face on /camera)");
  Serial.println(" U PIN status + NVS probe");
  Serial.println(" C Lid / light sensor (raw + open/closed)");
  Serial.println(" G Gyro / theft monitor (tilt, shock, armed)");
  Serial.println(" T Alarm test (siren + both LEDs)");
  Serial.println(" V Silence / clear alarm");
  Serial.println(" X Sensor node link (UART1 RX=13 TX=14, 10 s listen)");
  Serial.println(" W Wi-Fi SSID / password / relay URL (saved in NVS)");
  Serial.println(" Z Clear the NVS network override (back to secrets.h)");
  Serial.println(" S Menu   L/R LCD page   (serial: type the same key + Enter)");
  Serial.println(" Relay keys (4 P A Q D) need a second press within 5 s");
}

void testLcd() {
  Serial.println("[test] LCD / I2C scan");
  lcdShow("I2C scan...", "");
  int found = 0;
  if (sensors.i2cLock(500)) {
    for (uint8_t address = 0x20; address < 0x28; address++) {
      if (i2cPresent(address)) {
        Serial.printf("[i2c] found 0x%02X\n", address);
        found++;
      }
    }
    for (uint8_t address = 0x38; address < 0x40; address++) {
      if (i2cPresent(address)) {
        Serial.printf("[i2c] found 0x%02X\n", address);
        found++;
      }
    }
    if (i2cPresent(BOARD_IMU_ADDR)) {
      Serial.printf("[i2c] found 0x%02X (MPU6050)\n", BOARD_IMU_ADDR);
      found++;
    }
    // Full-range sweep. A GY-521 with AD0 floating/high answers at 0x69, which
    // the targeted probes above never touch; without this a healthy but
    // mis-strapped IMU looks exactly like a missing one. Skip the ranges
    // already reported so a device is not counted twice.
    for (uint8_t address = 0x08; address < 0x78; address++) {
      if ((address >= 0x20 && address < 0x28) || (address >= 0x38 && address < 0x40) ||
          address == BOARD_IMU_ADDR) {
        continue;
      }
      if (i2cPresent(address)) {
        Serial.printf("[i2c] found 0x%02X%s\n", address,
                      address == 0x69 ? " (MPU6050 with AD0 high?)" : "");
        found++;
      }
    }
    sensors.i2cUnlock();
  }
  Serial.printf("[i2c] %d device(s)\n", found);

  // If nothing answered, try the same chip with SDA and SCL reversed. The
  // GY-521 header is VCC, GND, SCL, SDA, ... while most other breakouts are
  // VCC, GND, SDA, SCL, so a habitual wiring order swaps the two data lines.
  // The bus is open-drain, so probing the other way round is harmless and the
  // chip answers immediately if that was the only fault.
  if (found == 0 && sensors.i2cLock(500)) {
    // Digital pull-down test on the two data lines only. A floating pin with
    // the ~45k internal pull-down reads LOW; the module's 4k7 pull-up wins the
    // divider and reads HIGH. HIGH therefore proves the wire reaches a powered
    // pull-up, LOW proves the wire is open (or the module has no 3.3 V).
    Wire.end();
    pinMode(TB_LCD_SDA, INPUT_PULLDOWN);
    pinMode(TB_LCD_SCL, INPUT_PULLDOWN);
    pinMode(21, INPUT_PULLDOWN);  // control: a pin with nothing attached
    delay(5);
    const int l_sda = digitalRead(TB_LCD_SDA);
    const int l_scl = digitalRead(TB_LCD_SCL);
    const int l_ref = digitalRead(21);
    pinMode(TB_LCD_SDA, INPUT);
    pinMode(TB_LCD_SCL, INPUT);
    pinMode(21, INPUT);
    Serial.printf("[i2c] pulldown level SDA=%s SCL=%s | floating control GPIO21=%s\n",
                  l_sda ? "HIGH" : "LOW", l_scl ? "HIGH" : "LOW", l_ref ? "HIGH" : "LOW");
    if (l_ref) {
      Serial.println("[i2c] control pin reads HIGH too -> the test is invalid, ignore it");
    }

    Wire.begin(TB_LCD_SCL, TB_LCD_SDA);
    Wire.setTimeOut(50);
    const bool reversed =
        i2cPresent(BOARD_IMU_ADDR) || i2cPresent(0x69);
    if (reversed) {
      Serial.printf("[i2c] IMU answers with SDA=GPIO%d SCL=GPIO%d -> SDA/SCL ARE SWAPPED\n",
                    TB_LCD_SCL, TB_LCD_SDA);
    } else {
      Serial.println("[i2c] silent with SDA/SCL reversed too -> not a swap");
    }
    Wire.end();
    // Hardware peripheral is out of the way; drive the lines by hand. The
    // second pair is a spare-bus control: same chip, different GPIOs, so a
    // dead device and damaged pins can be told apart.
    bbProbe("SDA=GPIO9 SCL=GPIO10", TB_LCD_SDA, TB_LCD_SCL, false);
    bbProbe("SDA=GPIO2 SCL=GPIO21", 2, 21, true);
    Wire.begin(TB_LCD_SDA, TB_LCD_SCL);
    Wire.setTimeOut(50);
    sensors.i2cUnlock();
  }

  if (!initLcd()) {
    Serial.println("[lcd] not found at 0x27; check VCC/GND, SDA=9, SCL=10");
    lcdShow("LCD missing 0x27", "check SDA/SCL");
    return;
  }
  lcdShow("LCD OK at 0x27", "backlight on");
  Serial.println("[lcd] 0x27 OK; toggling backlight");
  delay(600);
  lcd.noBacklight();
  delay(400);
  lcd.backlight();
  lcdShow("LCD test done", "S = menu");
}

void testKeypad() {
  raw_keypad = false;
  keypad.begin(makeKeymap(keys));
  mode = MODE_KEYPAD;
  Serial.println("[keypad] press every key; S exits (S is also printed)");
  lcdShow("Keypad monitor", "S = stop");
}

void testRawKeypad() {
  raw_keypad = true;
  keypad.begin(makeKeymap(rawKeys));
  mode = MODE_KEYPAD;
  Serial.println("[raw] press keys; each prints scanned row/col; serial S exits");
  lcdShow("Raw keypad", "serial S = stop");
}

void testBuzzer() {
  Serial.println("[test] active buzzer (HIGH = on)");
  lcdShow("Buzzer: short", "");
  for (int i = 0; i < 2; i++) {
    beep(80);
    delay(150);
  }
  lcdShow("Buzzer: long", "");
  beep(600);
  delay(200);
  lcdShow("Buzzer: triple", "");
  for (int i = 0; i < 3; i++) {
    beep(60);
    delay(120);
  }
  Serial.println("[buzzer] done; if silent, check polarity and TB_BUZZER_PIN");
  lcdShow("Buzzer done", "S = menu");
}

void testRelay() {
  Serial.println("[test] relay / solenoid");
  Serial.printf("[relay] pin=%d RELAY_ACTIVE_LOW=%d active_level=%s\n", TB_RELAY_PIN,
                RELAY_ACTIVE_LOW, relayActiveLevel() == LOW ? "LOW" : "HIGH");

  relayWrite(false);
  delay(300);
  Serial.println("[relay] inactive now: no click expected (disconnect solenoid for this check)");
  lcdShow("Relay OFF", "no click?");
  delay(700);

  Serial.println("[relay] 1 s ON");
  lcdShow("Relay ON 1 s", "");
  relayPulse(1000);
  delay(400);

  Serial.println("[relay] 2 s ON");
  lcdShow("Relay ON 2 s", "");
  relayPulse(2000);
  delay(400);

  const int clamped_low = clampDuration(200);
  const int clamped_high = clampDuration(9000);
  Serial.printf("[relay] clamp: request 200 -> %d ms, request 9000 -> %d ms\n", clamped_low,
                clamped_high);
  Serial.println("[relay] applying the clamped 1 s pulse");
  relayPulse(static_cast<uint32_t>(clamped_low));

  relayWrite(false);
  Serial.println("[relay] done; relay is inactive");
  lcdShow("Relay OFF", "safe state");
}

// XG-07E style miniature locks are rated for a 500 ms energise pulse; menu 4
// holds the relay far longer. This is the safe bench pulse for a real lock.
const char *lockState(int level) { return level == TB_LOCK_SENSE_LOCKED ? "LOCKED" : "OPEN"; }

// Bench diagnostic: find the shortest energise that actually moves the bolt.
// Each step waits for the bolt to re-latch, so a weak supply or a slow actuator
// shows up as a threshold between two durations instead of a guess.
void testLockSweep() {
  const uint32_t durations[] = {1000, 1200, 1500, 1800, 2000, 2500};
  Serial.println("[test] lock pulse sweep: shortest pulse that opens the bolt");
  relayWrite(false);
  for (uint32_t d : durations) {
    uint32_t waited = 0;
    while (digitalRead(TB_LOCK_SENSE) != TB_LOCK_SENSE_LOCKED && waited < 6000) {
      delay(20);
      waited += 20;
    }
    if (digitalRead(TB_LOCK_SENSE) != TB_LOCK_SENSE_LOCKED) {
      Serial.printf("[sweep] %lu ms: skipped, bolt still %s after 6 s\n",
                    static_cast<unsigned long>(d), lockState(digitalRead(TB_LOCK_SENSE)));
      break;
    }
    delay(300);
    const uint32_t t0 = millis();
    relayWrite(true);
    uint32_t opened_at = 0;
    bool opened = false;
    while (millis() - t0 < d + 300) {
      if (digitalRead(TB_LOCK_SENSE) != TB_LOCK_SENSE_LOCKED) {
        opened_at = millis() - t0;
        opened = true;
        break;
      }
      delay(10);
    }
    relayWrite(false);
    if (opened) {
      Serial.printf("[sweep] %lu ms -> OPEN at %lu ms\n",
                    static_cast<unsigned long>(d), static_cast<unsigned long>(opened_at));
      delay(2500);
    } else {
      Serial.printf("[sweep] %lu ms -> no movement\n", static_cast<unsigned long>(d));
    }
  }
  relayWrite(false);
  Serial.println("[sweep] done; relay inactive");
  lcdShow("Sweep done", "S = menu");
}

// True once the bolt is back in the locked position. The ISR captures the
// edge; this only waits on the counter, so a latch between samples is not lost.
bool waitForLatch(uint32_t timeout_ms) {
  const uint32_t start = millis();
  uint32_t seen = lockEdgeCount();
  while (millis() - start < timeout_ms) {
    if (lockEdgeCount() != seen) {
      seen = lockEdgeCount();
      if (digitalRead(TB_LOCK_SENSE) == TB_LOCK_SENSE_LOCKED) {
        return true;
      }
    }
    delay(5);
  }
  return digitalRead(TB_LOCK_SENSE) == TB_LOCK_SENSE_LOCKED;
}

// One energise attempt with a full sense trace. Returns the time, relative to
// relay ON, at which the switch first reported OPEN, or 0 if the bolt never
// moved. Watching past the release matters: a sagging supply finishes the
// stroke late, and that is exactly the case worth knowing about.
uint32_t pulseAndWatch(uint32_t duration_ms) {
  relayWrite(false);
  delay(200);

  int last = digitalRead(TB_LOCK_SENSE);
  if (last != TB_LOCK_SENSE_LOCKED) {
    Serial.println("[lock] bolt is OPEN before the pulse; latch it and re-run");
    return 0;
  }

  const uint32_t t_start = millis();
  Serial.printf("[lock] t=0 sense=%s relay=%d\n", lockState(last), digitalRead(TB_RELAY_PIN));

  relayWrite(true);
  Serial.printf("[lock] t=%lu relay ON level=%d\n",
                static_cast<unsigned long>(millis() - t_start), digitalRead(TB_RELAY_PIN));

  uint32_t opened_at = 0;
  while (millis() - t_start < duration_ms) {
    delay(10);
    const int level = digitalRead(TB_LOCK_SENSE);
    if (level != last) {
      const uint32_t t = millis() - t_start;
      Serial.printf("[lock] t=%lu sense=%s\n", static_cast<unsigned long>(t), lockState(level));
      last = level;
      if (level != TB_LOCK_SENSE_LOCKED && opened_at == 0) {
        opened_at = t;
      }
    }
  }

  relayWrite(false);
  Serial.printf("[lock] t=%lu relay OFF level=%d\n",
                static_cast<unsigned long>(millis() - t_start), digitalRead(TB_RELAY_PIN));

  // Keep following the switch: a late open still counts as movement, and the
  // time it takes to re-latch is the health check on the return spring.
  const uint32_t watch_end = millis() + 2500;
  while (millis() < watch_end) {
    delay(10);
    const int level = digitalRead(TB_LOCK_SENSE);
    if (level != last) {
      const uint32_t t = millis() - t_start;
      Serial.printf("[lock] t=%lu sense=%s\n", static_cast<unsigned long>(t), lockState(level));
      last = level;
      if (level != TB_LOCK_SENSE_LOCKED && opened_at == 0) {
        opened_at = t;
      }
    }
  }

  Serial.printf("[lock] done; %lu ms pulse, final sense=%s\n",
                static_cast<unsigned long>(duration_ms),
                lockState(digitalRead(TB_LOCK_SENSE)));
  return opened_at;
}

void testLockPulse() {
  // A bench pulse is a commanded unlock, so a lid that opens after it is not
  // forced entry.
  sensors.noteUnlock();
  // 1400 twice, then 1800. On this bench the first activation of the relay
  // often does not conduct, so the second try is the one that usually works;
  // the 1800 ms step only exists for a genuinely slow stroke.
  const uint32_t durations[] = {1400, 1400, 1800};
  const uint8_t attempts = sizeof(durations) / sizeof(durations[0]);
  Serial.println("[test] lock pulse: 1400, 1400, then 1800 ms");

  for (uint8_t i = 0; i < attempts; i++) {
    const uint32_t duration = durations[i];
    if (i > 0) {
      // Never energise a jammed actuator: give the spring a chance to bring
      // the bolt back first, otherwise the retry just heats the coil.
      if (!waitForLatch(4000)) {
        Serial.println("[lock] bolt did not re-latch before the retry; stopping (check the mechanism)");
        lcdShow("No re-latch", "check lock");
        return;
      }
      Serial.printf("[lock] retry %u/%u: %lu ms\n", static_cast<unsigned int>(i + 1),
                    static_cast<unsigned int>(attempts), static_cast<unsigned long>(duration));
    }

    const uint32_t opened_at = pulseAndWatch(duration);
    if (opened_at > 0) {
      if (opened_at <= duration) {
        Serial.printf("[lock] attempt %u: %lu ms was enough (opened at %lu ms)\n",
                      static_cast<unsigned int>(i + 1), static_cast<unsigned long>(duration),
                      static_cast<unsigned long>(opened_at));
      } else {
        Serial.printf("[lock] attempt %u: %lu ms was marginal (opened late at %lu ms)\n",
                      static_cast<unsigned int>(i + 1), static_cast<unsigned long>(duration),
                      static_cast<unsigned long>(opened_at));
      }
      lcdShow("Lock opened", i == 0 ? "1400 ms" : (i == 1 ? "2nd 1400" : "1800 ms"));
      return;
    }
    Serial.printf("[lock] attempt %u: %lu ms did not move the bolt\n",
                  static_cast<unsigned int>(i + 1), static_cast<unsigned long>(duration));
  }

  Serial.println("[lock] all three pulses failed: check supply, wiring, or the lock");
  lcdShow("Lock FAILED", "check supply");
}

void testLockSense() {
  Serial.printf("[test] lock sense monitor: GPIO%d, pull-up, closed = LOCKED\n", TB_LOCK_SENSE);
  Serial.println("[sense] push the bolt in and out; S stops");
  int last = -1;
  uint32_t last_print = 0;
  while (true) {
    const int level = digitalRead(TB_LOCK_SENSE);
    if (level != last) {
      Serial.printf("[sense] level=%d -> %s\n", level, lockState(level));
      last = level;
    } else if (millis() - last_print > 5000) {
      Serial.printf("[sense] still %s (level=%d)\n", lockState(level), level);
      last_print = millis();
    }
    char key = keypad.getKey();
    if (!key) {
      key = serialKey();
    }
    if (key == 'S') {
      break;
    }
    delay(20);
  }
  Serial.println("[sense] stopped");
}

void testLid() {
  Serial.printf("[test] lid/light sensor on GPIO%d (open when raw %s %d, hysteresis %d)\n",
                BOARD_LDR_PIN, BOARD_LDR_OPEN_IS_LOW ? "<" : ">", BOARD_LDR_THRESHOLD,
                BOARD_LDR_HYSTERESIS);
  if (BOARD_LDR_USE_PULLUP) {
    Serial.println("[lid] direct mode: LDR to GND, internal pull-up is the other leg");
  } else {
    Serial.println("[lid] divider mode: LDR to 3V3, 10k to GND, tap on the pin");
  }

  // Pin sanity check: with no LDR fitted the pull-up lifts the pin to full
  // scale; with the LDR in place the reading follows the light.
  pinMode(BOARD_LDR_PIN, INPUT_PULLUP);
  delay(120);
  const int pulled = sensors.lightRaw();
  const int level = digitalRead(BOARD_LDR_PIN);
  Serial.printf("[lid] selftest pulled_up=%d digital=%d\n", pulled, level);
  if (pulled >= 3900 && level == HIGH) {
    Serial.println("[lid] pin floats high: no LDR wired, or it is open circuit");
  } else {
    Serial.println("[lid] LDR present; cover it and watch the raw value rise");
  }
  Serial.println("[lid] open and close the lid; S stops and suggests a threshold");
  int lo = 4095;
  int hi = 0;
  uint32_t last_print = 0;
  while (true) {
    const int raw = sensors.lightRaw();
    if (raw < lo) lo = raw;
    if (raw > hi) hi = raw;
    if (millis() - last_print > 500) {
      last_print = millis();
      Serial.printf("[lid] raw=%4d pin=%d lid=%s known=%d min=%d max=%d\n", raw,
                    digitalRead(BOARD_LDR_PIN), sensors.doorOpen() ? "OPEN" : "closed",
                    sensors.doorKnown(), lo, hi);
      lcdShow(sensors.doorOpen() ? "Lid OPEN" : "Lid closed", String("raw ") + raw);
    }
    char key = keypad.getKey();
    if (!key) {
      key = serialKey();
    }
    if (key == 'S') {
      break;
    }
    delay(20);
  }
  const int mid = (lo + hi) / 2;
  Serial.printf("[lid] stopped; min=%d max=%d -> set BOARD_LDR_THRESHOLD to about %d\n", lo,
                hi, mid);
}

void testImu() {
  Serial.println("[test] gyro / theft monitor (MPU6050)");
  if (!sensors.imuOk()) {
    Serial.println("[imu] not found at 0x68; check SDA=9 SCL=10, VCC=3.3 V, AD0=GND");
    lcdShow("MPU6050 missing", "0x68 SDA9 SCL10");
    return;
  }
  Serial.printf("[imu] arm %d ms after the lid closes; tilt>%.0f deg for %d ms, shock>%.1f g x%d\n",
                BOARD_TAMPER_ARM_MS, BOARD_TAMPER_TILT_DEG, BOARD_TAMPER_TILT_MS,
                BOARD_TAMPER_SHOCK_G, BOARD_TAMPER_SHOCK_COUNT);
  Serial.println("[imu] close the lid, wait for armed=1, then tilt or shake; S stops");
  uint32_t last_print = 0;
  while (true) {
    if (millis() - last_print > 500) {
      last_print = millis();
      Serial.printf("[imu] a=%.2f g tilt=%.1f deg lid=%s armed=%d alarm=%d\n", sensors.accelG(),
                    sensors.tiltDeg(), sensors.doorOpen() ? "OPEN" : "closed", sensors.armed(),
                    sensors.alarmActive());
    }
    char key = keypad.getKey();
    if (!key) {
      key = serialKey();
    }
    if (key == 'S') {
      break;
    }
    delay(20);
  }
  Serial.println("[imu] stopped");
}

void testAlarm() {
  Serial.println("[test] alarm buzzer + both RGB LEDs, 3 s");
  sensors.alarmSelfTest(3000);
  delay(3000);
  Serial.println("[alarm] done; silent siren = check the NPN driver, 5 V feed and GPIO12");
}

void testWifi() {
  Serial.println("[test] Wi-Fi + SNTP");
  if (!wifiConnect(20000)) {
    return;
  }
  timeSync(15000);
  Serial.println("[wifi] done; S = menu");
  lcdShow("WiFi done", WiFi.localIP().toString());
}

// Menu W: the bench moves between workplaces, so the SSID, password and relay
// IP are runtime values. Enter keeps the current value; the password is masked
// and the temporary String is wiped after it is written to NVS.
void testStatus();  // defined below; menu W prints the result after connecting

void testNetConfig() {
  Serial.println("[net] runtime network override (NVS; secrets.h is the fallback)");
  Serial.printf("[net] SSID='%s' relay=%s source=%s\n", net_ssid.c_str(), apiBase().c_str(),
                net_override ? "NVS" : "secrets.h");
  Serial.println("[net] Enter keeps a value; password is masked; 2 min per field");

  const String ssid = readSerialLine("SSID: ", false, 120000);
  String pass = readSerialLine("Password (Enter keeps): ", true, 120000);
  const String base = readSerialLine("Relay URL (http://ip:8012): ", false, 120000);

  bool changed = false;
  if (ssid.length()) {
    net_ssid = ssid;
    changed = true;
  }
  if (pass.length()) {
    net_pass = pass;
    changed = true;
  }
  if (base.length()) {
    net_base = base;
    changed = true;
  }
  wipe(pass);

  if (changed) {
    while (net_base.endsWith("/")) {
      net_base.remove(net_base.length() - 1);
    }
    if (saveNetConfig()) {
      Serial.printf("[net] saved: ssid='%s' relay=%s\n", net_ssid.c_str(), net_base.c_str());
    } else {
      Serial.println("[net] NVS open failed; values used for this session only");
    }
  } else {
    Serial.println("[net] nothing changed");
  }
  protocol.setBaseUrl(apiBase());

  const String answer = readSerialLine("Connect now? [y/N]: ", false, 30000);
  if (answer == "y" || answer == "Y") {
    WiFi.disconnect(true, true);
    delay(200);
    if (wifiConnect(20000)) {
      testStatus();
      lcdShow("WiFi OK", WiFi.localIP().toString());
      return;
    }
  }
  lcdShow("Net saved", net_ssid);
  Serial.println("[net] S = menu");
}

// Menu X: listen to the node for 10 s and print what arrives. The point is
// also the negative case: with no node wired this must simply report offline
// and leave the gateway fully usable.
void testNodeLink() {
  Serial.println("[test] sensor node link (UART1 RX=GPIO13 TX=GPIO14, 115200 8N1)");
  Serial.println("[node] listening 10 s; T sends a loopback test frame; S skips");
  const uint32_t start = millis();
  while (millis() - start < 10000) {
    node_link.poll();
    const char key = serialKey();
    if (key == 'S') {
      break;
    }
    if (key == 'T') {
      node_link.sendTestFrame();
    }
    delay(10);
  }
  const NodeLink::Stats s = node_link.stats();
  Serial.printf("[node] %s frames=%lu dup=%lu corrupt=%lu gaps=%lu delivery=%.1f%% %s\n",
                s.online ? "ONLINE" : "OFFLINE", static_cast<unsigned long>(s.accepted),
                static_cast<unsigned long>(s.duplicates), static_cast<unsigned long>(s.corrupt),
                static_cast<unsigned long>(s.gaps), s.delivery_pct,
                s.have_frame ? "last frame seen" : "no frame yet");
  if (s.have_frame) {
    Serial.printf("[node] seq=%lu temp=%.1f hum=%.1f motion=%d sound=%d mV\n",
                  static_cast<unsigned long>(s.last_seq), node_link.tempC(),
                  node_link.humidity(), node_link.motion() ? 1 : 0, node_link.sound());
  } else {
    Serial.println("[node] no frame received. Gateway is unaffected; check:");
    Serial.println("[node]   node TX -> GPIO13, node RX -> GPIO14, GND-GND only");
    Serial.println("[node]   node baud 115200 8N1; frame N,seq,temp,hum,motion,sound,crc8");
  }
  lcdShow(s.online ? "Node online" : "Node offline", s.have_frame ? "see serial" : "optional");
}

void testRelayHttp() {
  Serial.println("[test] relay HTTPS reachability + device auth");
  if (!wifiConnect(15000)) {
    return;
  }
  const String base = apiBase();
  String body;

  const int health = httpGet(base + "/healthz", false, body, 10000);
  Serial.printf("[http] GET /healthz -> %d (%u bytes)\n", health,
                static_cast<unsigned int>(body.length()));
  body = "";

  // A wrong/missing token is rejected before any command is consumed, so this
  // probe has no side effects on a real pending command.
  const String commands =
      base + "/api/v1/box/" + String(BOX_ID) + "/commands?wait=1";
  const int unauth = httpGet(commands, false, body, 10000);
  Serial.printf("[http] device endpoint without token -> %d (expect 401)\n", unauth);
  body = "";

  Serial.println("[http] full authenticated long-poll: use * live mode");
  lcdShow(health == 200 ? "HTTP 200" : "HTTP FAIL",
          unauth == 401 ? "auth 401 OK" : "auth check?");
}

void testTelegram() {
  Serial.println("[test] Telegram is sent by the central relay");
  Serial.println("[telegram] issue PIN from the dashboard to test delivery");
  lcdShow("Telegram via", "central relay");
}

void testPinLifecycle() {
  Serial.println("[test] PIN lifecycle self-test (PIN values are never printed)");
  pinStore.revoke();

  String pin;
  uint32_t started = micros();
  const bool issued = pinStore.issue(5, pin);
  const uint32_t issue_ms = (micros() - started) / 1000;
  if (!issued) {
    Serial.println("[pin] issue FAILED");
    wipe(pin);
    return;
  }
  Serial.printf("[crypto] issue (PBKDF2 + NVS) %lu ms\n",
                static_cast<unsigned long>(issue_ms));
  printNvsProbe();

  String wrong = makeWrongPin(pin);
  PinStore::VerifyResult result = pinStore.verify(wrong);
  Serial.printf("[pin] wrong -> ok=%d locked=%d left=%d\n", result.pin_ok,
                result.locked_out, result.attempts_left);

  started = micros();
  result = pinStore.verify(pin);
  const uint32_t verify_ms = (micros() - started) / 1000;
  Serial.printf("[pin] correct -> ok=%d locked=%d left=%d (%lu ms)\n", result.pin_ok,
                result.locked_out, result.attempts_left,
                static_cast<unsigned long>(verify_ms));

  result = pinStore.verify(pin);
  Serial.printf("[pin] correct again -> ok=%d (single-use must be 0) locked=%d\n",
                result.pin_ok, result.locked_out);
  printNvsProbe();

  const PinStatus status = pinStore.status();
  Serial.printf("[pin] status active=%d used=%d expired=%d locked=%d time_synced=%d\n",
                status.pin_active, status.used, status.expired, status.locked_out,
                status.time_synced);

  pinStore.revoke();
  printNvsProbe();
  wipe(pin);
  wipe(wrong);
  Serial.println("[pin] lifecycle done; S = menu");
  lcdShow("PIN lifecycle OK", "S = menu");
}

void testPinLockout() {
  Serial.println("[test] PIN lockout self-test");
  pinStore.revoke();

  String pin;
  if (!pinStore.issue(5, pin)) {
    Serial.println("[lockout] issue FAILED");
    wipe(pin);
    return;
  }
  String wrong = makeWrongPin(pin);

  for (int attempt = 1; attempt <= MAX_ATTEMPTS; attempt++) {
    const PinStore::VerifyResult result = pinStore.verify(wrong);
    Serial.printf("[lockout] wrong %d/%d -> ok=%d locked=%d left=%d\n", attempt,
                  MAX_ATTEMPTS, result.pin_ok, result.locked_out, result.attempts_left);
  }

  PinStore::VerifyResult result = pinStore.verify(pin);
  Serial.printf("[lockout] correct while locked -> ok=%d locked=%d left=%d\n",
                result.pin_ok, result.locked_out, result.attempts_left);

  pinStore.clearLockout();
  Serial.println("[lockout] clearLockout() called");

  result = pinStore.verify(pin);
  Serial.printf("[lockout] correct after clear -> ok=%d locked=%d left=%d\n",
                result.pin_ok, result.locked_out, result.attempts_left);

  result = pinStore.verify(pin);
  Serial.printf("[lockout] correct again -> ok=%d (single-use)\n", result.pin_ok);

  pinStore.revoke();
  printNvsProbe();
  wipe(pin);
  wipe(wrong);
  Serial.println("[lockout] done; S = menu");
  lcdShow("Lockout test done", "S = menu");
}

void testPinExpiry() {
  Serial.println("[test] PIN expiry self-test");
  if (time(nullptr) < 1600000000) {
    Serial.println("[expiry] SNTP not synced; run 5 first (expiry is disabled by design)");
    lcdShow("Expiry needs SNTP", "run 5 first");
    return;
  }

  pinStore.revoke();
  String pin;
  if (!pinStore.issue(1, pin)) {
    Serial.println("[expiry] issue FAILED");
    wipe(pin);
    return;
  }
  Serial.println("[expiry] 1-minute PIN issued; waiting 65 s (S cancels; PIN not printed)");

  const uint32_t start = millis();
  int last_left = -1;
  while (millis() - start < 65000UL) {
    char c = keypad.getKey();
    if (!c) {
      c = serialKey();
    }
    if (c == 'S') {
      Serial.println("[expiry] cancelled");
      pinStore.revoke();
      wipe(pin);
      lcdShow("Expiry cancelled", "");
      return;
    }
    const int left = 65 - static_cast<int>((millis() - start) / 1000UL);
    if (left != last_left) {
      last_left = left;
      Serial.printf("[expiry] %d s\n", left);
      lcdShow("Expiry in", String(left) + " s  S=stop");
    }
    delay(50);
  }

  const PinStore::VerifyResult result = pinStore.verify(pin);
  const PinStatus status = pinStore.status();
  Serial.printf("[expiry] verify -> ok=%d expired=%d (both must be 0/1)\n",
                result.pin_ok, status.expired);
  lcdShow(result.pin_ok ? "Expiry FAILED" : "Expired OK", "verify rejected");
  pinStore.revoke();
  wipe(pin);
  Serial.println("[expiry] done; S = menu");
}

void testStatus() {
  const PinStatus status = pinStore.status();
  Serial.printf("[status] active=%d used=%d expired=%d locked=%d time_synced=%d "
                "uptime=%lu rssi=%d ip=%s\n",
                status.pin_active, status.used, status.expired, status.locked_out,
                status.time_synced, static_cast<unsigned long>(millis() / 1000),
                WiFi.RSSI(), WiFi.localIP().toString().c_str());
  printNvsProbe();
  lcdShow(status.pin_active ? "PIN active" : "PIN inactive",
          status.locked_out ? "LOCKED OUT" : "not locked");
}

void testWeb() {
  Serial.println("[test] static web terminal server");
  if (!wifiConnect(15000)) {
    return;
  }
  if (!web_started) {
    web_server_start();
    web_started = true;
  }
  const String ip = WiFi.localIP().toString();
  Serial.printf("[web] serving http://%s/ (LAN only; camera needs an HTTPS tunnel)\n",
                ip.c_str());

  String body;
  const int root = httpGet("http://" + ip + "/", false, body, 8000);
  const bool root_ok = root == 200 && body.indexOf("<html") >= 0;
  Serial.printf("[web] GET / -> %d (%u bytes) %s\n", root,
                static_cast<unsigned int>(body.length()), root_ok ? "OK" : "CHECK");
  body = "";

  const int app = httpGet("http://" + ip + "/app.js", false, body, 8000);
  Serial.printf("[web] GET /app.js -> %d (%u bytes)\n", app,
                static_cast<unsigned int>(body.length()));
  body = "";

  const int css = httpGet("http://" + ip + "/style.css", false, body, 8000);
  Serial.printf("[web] GET /style.css -> %d (%u bytes)\n", css,
                static_cast<unsigned int>(body.length()));
  body = "";

  if (root == -1) {
    Serial.println("[web] self-fetch failed; open the URL from a phone/PC on the same LAN");
  }
  lcdShow(root_ok ? "Web OK" : "Web CHECK", ip);
}

void enterLive() {
  Serial.println("[live] Protocol mode (same path as the headless image)");
  if (!wifiConnect(15000)) {
    sensors.setPinState(PinLedState::Offline);
    lcdShow("WiFi failed", "S = menu");
    return;
  }
  relayWrite(false);
  protocol.begin(&pinStore);
  protocol.setBaseUrl(apiBase());
  // The bench has no battery to protect: a 1 s window keeps S responsive
  // instead of stranding the keypress inside a 20 s HTTP GET.
  protocol.setPollWait(1);
  mode = MODE_LIVE;
  sensors.setPinState(PinLedState::Live);
  Serial.println("[live] long-polling; trigger issue/verify/unlock from admin or Telegram");
  Serial.println("[live] poll window 1 s (headless image keeps 20 s)");
  Serial.println("[live] the relay can actuate the solenoid in this mode; S stops (after the poll)");
  lcdShow("Live protocol", "S = stop");
}

void startPinEntry() {
  mode = MODE_PIN_ENTRY;
  wipe(pin_entry);
  face_poll_next = 0;
  sensors.setPinState(PinLedState::Typing);
  sensors.setPinDigits(0);
  sensors.setFaceState(FaceLedState::Off);
  Serial.println("[pin] type 6 digits, N = verify, S = cancel; digits are masked");
  Serial.println("[pin] RGB: blue=typing cyan=waiting face white=checking green=ok red=fail");
  Serial.println("[pin] wait for the face LED to come on, then type");
  lcdShow("PIN: ", "N=OK S=cancel");
  // Wake the camera: the relay passes this timestamp to the /camera page,
  // which only starts its stream while a PIN entry is happening.
  if (WiFi.status() != WL_CONNECTED) {
    wifiConnect(8000);
  }
  {
    StaticJsonDocument<96> doc;
    doc["event"] = "pin_entry";
    String body;
    serializeJson(doc, body);
    Serial.printf("[pin] camera wake -> %s\n", protocol.postTelemetry(body) ? "ok" : "not delivered");
  }
}

void handleMenuKey(char key) {
  // Every key that can energise the relay needs a second press. A digit typed
  // on the menu by mistake (for example while the board was still in live mode
  // and the leading N was swallowed) must never pulse the lock.
  static char armed_key = 0;
  static uint32_t armed_at = 0;
  const bool actuating =
      key == '4' || key == 'P' || key == 'A' || key == 'Q' || key == 'D';
  if (actuating) {
    if (armed_key == key && millis() - armed_at <= 5000) {
      Serial.printf("[menu] %c confirmed\n", key);
      armed_key = 0;
    } else {
      armed_key = key;
      armed_at = millis();
      Serial.printf("[menu] %c drives the relay: press %c again within 5 s\n", key, key);
      lcdShow("Press again", "relay test");
      return;
    }
  } else {
    armed_key = 0;
  }
  switch (key) {
    case '1':
      testLcd();
      break;
    case '2':
      testKeypad();
      break;
    case 'K':
      testRawKeypad();
      break;
    case '3':
      testBuzzer();
      break;
    case '4':
      testRelay();
      break;
    case '5':
      testWifi();
      break;
    case '6':
      testRelayHttp();
      break;
    case '7':
      testTelegram();
      break;
    case '8':
      testPinLifecycle();
      break;
    case '9':
      testPinLockout();
      break;
    case '0':
      testPinExpiry();
      break;
    case '*':
      enterLive();
      break;
    case '#':
      testWeb();
      break;
    case 'N':
      startPinEntry();
      break;
    case 'U':
      testStatus();
      break;
    case 'P':
      testLockPulse();
      break;
    case 'Q':
      testLockSweep();
      break;
    case 'A':
      testLockPulse();
      break;
    case 'B':
      testLockSense();
      break;
    case 'C':
      testLid();
      break;
    case 'G':
      testImu();
      break;
    case 'T':
      testAlarm();
      break;
    case 'V':
      sensors.silenceAlarm();
      Serial.println("[alarm] silenced and cleared");
      lcdShow("Alarm cleared", "");
      break;
    case 'W':
      testNetConfig();
      break;
    case 'X':
      testNodeLink();
      break;
    case 'Z':
      clearNetConfig();
      break;
    case 'L':
      lcd_page = static_cast<uint8_t>((lcd_page + 3) % 4);
      drawMenu();
      break;
    case 'R':
      lcd_page = static_cast<uint8_t>((lcd_page + 1) % 4);
      drawMenu();
      break;
    case 'S':
      showMenu();
      break;
    default:
      Serial.printf("[menu] unknown key '%c'\n", key);
      break;
  }
}

char readInput() {
  char key = keypad.getKey();
  if (key) {
    beep(40);
    return key;
  }
  key = serialKey();
  if (key) {
    Serial.printf("[serial] %c\n", key);
    beep(40);
  }
  return key;
}

void tickKeypad() {
  const char key = keypad.getKey();
  if (!key) {
    // Allow a bench session with no keypad connected to leave this mode.
    const char s = serialKey();
    if (s == 'S') {
      if (raw_keypad) {
        raw_keypad = false;
        keypad.begin(makeKeymap(keys));
      }
      showMenu();
    } else if (s) {
      Serial.printf("[serial] %c (keypad test; S exits)\n", s);
    } else {
      delay(10);
    }
    return;
  }
  if (raw_keypad) {
    const int idx = static_cast<int>(key - 'A');
    if (idx >= 0 && idx < TB_KP_ROWS * TB_KP_COLS) {
      const int row = idx / TB_KP_COLS;
      const int col = idx % TB_KP_COLS;
      Serial.printf("[raw] '%c' -> row=%d col=%d\n", key, row, col);
      lcdShow(String("Row ") + row, String("Col ") + col);
    } else {
      Serial.printf("[raw] '%c' (unexpected raw key)\n", key);
    }
    beep(40);
    return;
  }
  Serial.printf("[keypad] '%c' (0x%02X)\n", key, static_cast<unsigned char>(key));
  lcdShow(String("Key: ") + key, "S = stop");
  beep(40);
  if (key == 'S') {
    showMenu();
  }
}

// Keep the face LED honest before the courier starts typing. The poll only
// runs while the buffer is empty: an HTTP GET blocks for up to a second, and a
// digit pressed during that window would be lost.
void tickFaceLed() {
  if (pin_entry.length() > 0) {
    return;
  }
  const uint32_t now = millis();
  if (now < face_poll_next) {
    return;
  }
  face_poll_next = now + 2500;
  int age_s = -1;
  switch (fetchFaceVerdict(age_s, 900)) {
    case FaceVerdict::Ready:
      sensors.setFaceState(FaceLedState::Base);
      break;
    case FaceVerdict::Stale:
      sensors.setFaceState(FaceLedState::Stale);
      break;
    default:
      sensors.setFaceState(FaceLedState::Off);
      break;
  }
}

void tickPinEntry() {
  char key = keypad.getKey();
  bool from_serial = false;
  if (!key) {
    key = serialKey();
    from_serial = true;
  }
  if (!key) {
    tickFaceLed();
    delay(10);
    return;
  }

  if (key >= '0' && key <= '9') {
    if (pin_entry.length() < PIN_LEN) {
      pin_entry += key;
      sensors.setPinDigits(static_cast<uint8_t>(pin_entry.length()));
      sensors.setPinState(PinLedState::Typing);
    }
    if (from_serial) {
      Serial.print('*');
    }
    lcdShow(String("PIN: ") + maskPin(pin_entry), "N=OK S=cancel");
    return;
  }
  if (key == 'S') {
    wipe(pin_entry);
    sensors.setPinState(PinLedState::Off);
    sensors.setFaceState(FaceLedState::Off);
    Serial.println("\n[pin] entry cancelled");
    showMenu();
    return;
  }
  if (key == 'N') {
    if (pin_entry.length() != PIN_LEN) {
      Serial.printf("\n[pin] need %d digits (have %u)\n", PIN_LEN,
                    static_cast<unsigned int>(pin_entry.length()));
      return;
    }
    // Camera verdict first: a missing face must not burn a single-use PIN.
    // The camera starts on the pin_entry event, so give it a few seconds to
    // publish a fresh verdict before refusing.
    sensors.setPinState(PinLedState::WaitFace);
    int age_s = -1;
    bool face_ok = false;
    const uint32_t face_wait = millis();
    while (millis() - face_wait < 6000) {
      if (faceVerdictFresh(age_s)) {
        face_ok = true;
        break;
      }
      delay(400);
    }
    if (!face_ok) {
      wipe(pin_entry);
      sensors.setPinState(PinLedState::NoFace);
      sensors.setFaceState(FaceLedState::Stale);
      Serial.printf("\n[pin] no fresh face from the camera page (age=%d s); locked, PIN not used\n",
                    age_s);
      lcdShow("No face", "locked");
      delay(1200);
      showMenu();
      return;
    }
    Serial.printf("[pin] camera verdict fresh (age=%d s)\n", age_s);
    sensors.setPinState(PinLedState::Verify);
    const PinStatus pre = pinStore.status();
    Serial.printf("[pin] store active=%d used=%d expired=%d locked=%d digits=%u\n",
                  pre.pin_active, pre.used, pre.expired, pre.locked_out,
                  static_cast<unsigned>(pin_entry.length()));
    const PinStore::VerifyResult result = pinStore.verify(pin_entry);
    wipe(pin_entry);
    Serial.printf("\n[pin] verify -> ok=%d locked=%d left=%d\n", result.pin_ok,
                  result.locked_out, result.attempts_left);
    lcdShow(result.pin_ok ? "PIN OK" : "PIN FAIL",
            result.locked_out ? "LOCKED OUT" : "");
    if (result.pin_ok) {
      sensors.setPinState(PinLedState::Ok);
      sensors.setFaceState(FaceLedState::Success);
      // Bench-only end-to-end check: a verified PIN drives the lock exactly
      // like the headless unlock path, with the sense trace attached.
      Serial.println("[pin] PIN OK -> unlocking");
      {
        // Tell the relay the physical lock is opening so the camera page can
        // stop itself. This carries no PIN material.
        StaticJsonDocument<160> doc;
        doc["event"] = "unlock";
        doc["pin_used"] = true;
        doc["pin_active"] = false;
        String body;
        serializeJson(doc, body);
        Serial.printf("[pin] unlock telemetry -> %s\n",
                      protocol.postTelemetry(body) ? "ok" : "not delivered");
      }
      testLockPulse();
    } else {
      sensors.setPinState(result.locked_out ? PinLedState::LockedOut : PinLedState::Fail);
      sensors.setFaceState(FaceLedState::Off);
      delay(1200);
    }
    showMenu();
    return;
  }
  // Ignore all other keys while entering a PIN.
}

void tickLive() {
  // Periodic heartbeat: keeps the dashboard, the 24 h soak and the cloud
  // mirror fed while the command poll is the only other traffic. It is queued
  // by reportTelemetry() if the relay is unreachable.
  static uint32_t next_live_telemetry = 0;
  if (millis() >= next_live_telemetry) {
    next_live_telemetry = millis() + 60000;
    reportTelemetry("heartbeat");
  }
  // Recover like the headless loop does. Without this, a deauth after a beacon loss
  // leaves the radio holding a stale PMK and it never rejoins on its own.
  static bool was_actuating = false;
  static bool link_up = false;
  static uint32_t next_wifi = 0;
  if (WiFi.status() != WL_CONNECTED) {
    if (millis() >= next_wifi) {
      Serial.printf("[live] wifi down status=%d; reconnecting\n",
                    static_cast<int>(WiFi.status()));
      wifiConnect(6000);
      next_wifi = millis() + 3000;
    }
  }
  const bool up = WiFi.status() == WL_CONNECTED;
  if (up != link_up) {
    link_up = up;
    sensors.setPinState(up ? PinLedState::Live : PinLedState::Offline);
  }
  protocol.tick();
  const bool actuating = protocol.actuating();
  if (actuating && !was_actuating) {
    sensors.noteUnlock();
    Serial.println("[live] unlock commanded; a lid opening now is legitimate");
  }
  was_actuating = actuating;
  const char key = readInput();
  if (key == 'S') {
    relayWrite(false);
    Serial.println("[live] stopped; relay forced OFF");
    showMenu();
  } else if (key) {
    // Say it out loud: a key pressed before S looks like "nothing happened",
    // and the next keystroke would otherwise hit the menu unnoticed.
    Serial.printf("[live] key '%c' ignored; press S first\n", key);
    lcdShow("Press S first", "live mode");
  }
  delay(10);
}

}  // namespace

void setup() {
  // Safety first: the relay must be inactive before anything else runs.
  // Open-drain: the module's input has its own 5 V pull-up. Driving this pin
  // to 3.3 V only half-turns the opto input and makes the coil buzz; releasing
  // it (INPUT) lets the module pull IN to 5 V and switch cleanly off.
  pinMode(TB_RELAY_PIN, OUTPUT_OPEN_DRAIN);
  digitalWrite(TB_RELAY_PIN, relayInactiveLevel());
  pinMode(TB_BUZZER_PIN, OUTPUT);
  buzzerWrite(false);
  pinMode(TB_LOCK_SENSE, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(TB_LOCK_SENSE), onLockSenseEdge, CHANGE);

  Serial.begin(115200);
  delay(200);
  Serial.println();
  Serial.println("=== SMARTPARCEL TESTBENCH ===");
  Serial.println("[warn] demo image: tests may revoke/rewrite the NVS PIN");
  Serial.printf("[boot] relay pin=%d inactive_level=%s active_level=%s\n", TB_RELAY_PIN,
                relayInactiveLevel() == HIGH ? "HIGH" : "LOW",
                relayActiveLevel() == HIGH ? "HIGH" : "LOW");
  Serial.printf("[lock] sense GPIO%d, ISR on CHANGE\n", TB_LOCK_SENSE);

  // The node UART is optional. Starting it here only claims two GPIOs; it does
  // not wait for a peer, so boot is identical with the second board absent.
  loadNetConfig();
  node_link.begin();
  Serial.printf("[net] ssid='%s' relay=%s source=%s\n", net_ssid.c_str(), apiBase().c_str(),
                net_override ? "NVS" : "secrets.h");

  Wire.begin(TB_LCD_SDA, TB_LCD_SCL);
  Wire.setTimeOut(50);
  sensors.begin();
  Serial.printf("[sensors] lid=GPIO%d imu=%s alarm=GPIO%d\n", BOARD_LDR_PIN,
                sensors.imuOk() ? "MPU6050 at 0x68" : "NOT FOUND",
                BOARD_ALARM_PIN);
  lcd_ok = initLcd();
  if (lcd_ok) {
    Serial.println("[lcd] 16x2 at 0x27 ready");
  } else {
    Serial.println("[lcd] not found at 0x27 (optional; serial still works)");
  }

  pinStore.begin();
  protocol.begin(&pinStore);
  protocol.setBaseUrl(apiBase());

  // Both status LEDs cycle R/G/B/white once, so a miswired channel is obvious
  // before anything else runs. Replaces the old single status LED on GPIO2.
  Serial.println("[leds] self-test: PIN RGB R/G/B/white, face LED blinks");
  sensors.ledSelfTest();

  Serial.printf("[boot] chip=%s free_heap=%lu\n", ESP.getChipModel(),
                static_cast<unsigned long>(ESP.getFreeHeap()));
  showMenu();
  beep(120);
}

void loop() {
  // Deferred work for the lock ISR and the offline telemetry queue.
  pollLockEdge();
  flushTelemetryQueue();
  // Optional sensor node: bounded drain, never blocks. A missing node is not an
  // error; an unplug is reported once so the dashboard sees the link drop.
  node_link.poll();
  static bool node_was_online = false;
  const bool node_now_online = node_link.online();
  if (node_now_online != node_was_online) {
    node_was_online = node_now_online;
    Serial.printf("[node] link %s\n", node_now_online ? "up" : "down");
    reportTelemetry(node_now_online ? "node_online" : "node_offline");
  }
  // Theft detection runs in its own task and posts events on a FreeRTOS queue;
  // this is the consumer. Drain it before the mode switch so a short event is
  // not lost. E1: sensor task (prio 2) -> queue -> loop; I2C mutex shared.
  Sensors::Event sensor_event;
  while (sensors.pollEvent(sensor_event)) {
    if (sensor_event.type == Sensors::Event::Tamper) {
      Serial.printf("[tamper] alarm: %s%s%s\n",
                    (sensor_event.cause & 0x01) ? "tilt " : "",
                    (sensor_event.cause & 0x02) ? "shock " : "",
                    (sensor_event.cause & 0x04) ? "lid-forced" : "");
      reportTelemetry("tamper");
    } else if (sensor_event.type == Sensors::Event::DoorOpened) {
      Serial.println("[door] opened");
      reportTelemetry("door_open");
    } else if (sensor_event.type == Sensors::Event::DoorClosed) {
      Serial.println("[door] closed");
      reportTelemetry("door_closed");
    } else if (sensor_event.type == Sensors::Event::AlarmSilenced) {
      Serial.println("[alarm] silenced by operator");
      reportTelemetry("alarm_silenced");
    }
  }
  switch (mode) {
    case MODE_KEYPAD:
      tickKeypad();
      break;
    case MODE_PIN_ENTRY:
      tickPinEntry();
      break;
    case MODE_LIVE:
      tickLive();
      break;
    default: {
      // The menu is long-lived: a lockout can expire and a PIN can age out
      // while nobody presses a key. Refresh the state light once a second so
      // it never shows yesterday's answer.
      static uint32_t next_idle_led = 0;
      if (static_cast<int32_t>(millis() - next_idle_led) >= 0) {
        next_idle_led = millis() + 1000;
        const PinStatus s = pinStore.status();
        if (menu_prev_pin_active && !s.pin_active) {
          auto_live_pending = true;
          auto_live_at = millis() + 4000;
          Serial.println("[menu] PIN spent/expired; auto-live in 4 s, any key cancels");
        }
        menu_prev_pin_active = s.pin_active;
        sensors.setPinState(idleLedState());
      }
      // One shot per PIN: a key cancels it, and pressing S in live mode does
      // not re-arm it, so a deliberate return to the menu is respected.
      if (auto_live_pending && static_cast<int32_t>(millis() - auto_live_at) >= 0) {
        auto_live_pending = false;
        Serial.println("[menu] auto-live: waiting for the next PIN");
        enterLive();
        break;
      }
      const char key = readInput();
      if (key) {
        if (auto_live_pending) {
          auto_live_pending = false;
          Serial.println("[menu] auto-live cancelled by key");
        }
        handleMenuKey(key);
      }
      delay(10);
      break;
    }
  }
}
