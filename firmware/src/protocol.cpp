#include "protocol.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include "config.h"
#include "secrets.h"
#if !DEV_INSECURE_TLS
#include "tls_roots.h"
#endif

namespace {

String base_override;  // set by Protocol::setBaseUrl(); empty = API_BASE

String relayBaseUrl() {
  String base = base_override.length() ? base_override : String(API_BASE);
  while (base.endsWith("/")) {
    base.remove(base.length() - 1);
  }
  return base;
}

String commandUrl(uint8_t wait_s) {
  return relayBaseUrl() + "/api/v1/box/" + BOX_ID + "/commands?wait=" + String(wait_s);
}

String ackUrl() {
  return relayBaseUrl() + "/api/v1/box/" + BOX_ID + "/ack";
}

void configureRelayTls(WiFiClientSecure &client) {
  client.setTimeout(HTTP_TIMEOUT_MS / 1000);
#if DEV_INSECURE_TLS
  client.setInsecure();
#else
  client.setCACert(RELAY_ROOT_CA);
#endif
}

void driveRelay(bool active) {
  const int level = RELAY_ACTIVE_LOW ? (active ? LOW : HIGH) : (active ? HIGH : LOW);
  digitalWrite(RELAY_PIN, level);
}

const char *boolJson(bool value) {
  return value ? "true" : "false";
}

}  // namespace

void Protocol::begin(PinStore *store) {
  store_ = store;
  state_ = State::POLL;
  ack_body_ = "";
  for (uint8_t i = 0; i < CMD_DEDUPE_SLOTS; i++) {
    dedupe_[i] = "";
  }
}

void Protocol::setPollWait(uint8_t seconds) {
  // A zero-second wait would turn the long-poll into a busy loop; 30 s is
  // already the HTTP timeout, so anything longer cannot be held by the relay.
  if (seconds < 1) {
    seconds = 1;
  }
  if (seconds > 30) {
    seconds = 30;
  }
  poll_wait_s_ = seconds;
}

void Protocol::setBaseUrl(const String &base) {
  base_override = base;
  while (base_override.endsWith("/")) {
    base_override.remove(base_override.length() - 1);
  }
}

void Protocol::tick() {
  if (store_ == nullptr) {
    return;
  }
  // Safety first: the actuation window must finish even if Wi-Fi drops.
  if (state_ == State::ACTUATE) {
    updateActuation();
    return;
  }
  if (state_ == State::ACK) {
    if (WiFi.status() == WL_CONNECTED) {
      processAck();
    }
    return;
  }
  if (WiFi.status() != WL_CONNECTED) {
    return;
  }
  poll();
}

int Protocol::httpGet(const String &url, String &response) {
  if (url.startsWith("https://")) {
    WiFiClientSecure client;
    configureRelayTls(client);
    HTTPClient http;
    if (!http.begin(client, url)) {
      return -1;
    }
    http.setTimeout(HTTP_TIMEOUT_MS);
    http.addHeader("X-Device-Token", DEVICE_TOKEN);
    const int code = http.GET();
    if (code > 0) {
      response = http.getString();
    }
    http.end();
    return code;
  }

  WiFiClient client;
  HTTPClient http;
  if (!http.begin(client, url)) {
    return -1;
  }
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.addHeader("X-Device-Token", DEVICE_TOKEN);
  const int code = http.GET();
  if (code > 0) {
    response = http.getString();
  }
  http.end();
  return code;
}

int Protocol::httpPostJson(const String &url, const String &body, uint32_t timeout_ms) {
  if (url.startsWith("https://")) {
    WiFiClientSecure client;
    configureRelayTls(client);
    HTTPClient http;
    if (!http.begin(client, url)) {
      return -1;
    }
    http.setTimeout(timeout_ms);
    http.addHeader("Content-Type", "application/json");
    http.addHeader("X-Device-Token", DEVICE_TOKEN);
    const int code = http.POST(body);
    http.end();
    return code;
  }

  WiFiClient client;
  HTTPClient http;
  if (!http.begin(client, url)) {
    return -1;
  }
  http.setTimeout(timeout_ms);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Device-Token", DEVICE_TOKEN);
  const int code = http.POST(body);
  http.end();
  return code;
}

bool Protocol::postTelemetry(const String &json) {
  if (WiFi.status() != WL_CONNECTED) {
    return false;
  }
  const String url = relayBaseUrl() + "/api/v1/devices/" + BOX_ID + "/telemetry";
  const int code = httpPostJson(url, json, 5000);
  return code >= 200 && code < 300;
}

void Protocol::poll() {
  String body;
  const int code = httpGet(commandUrl(poll_wait_s_), body);
  if (code != 200) {
    if (code > 0) {
      Serial.printf("[relay] poll HTTP %d\n", code);
    }
    return;
  }

  DynamicJsonDocument doc(4096);
  const DeserializationError error = deserializeJson(doc, body);
  body = "";
  if (error) {
    Serial.printf("[relay] bad JSON: %s\n", error.c_str());
    return;
  }

  JsonVariant command = doc["command"];
  if (command.isNull()) {
    return;
  }

  const String id = command["id"].as<String>();
  const String type = command["type"].as<String>();
  if (id.length() == 0 || type.length() == 0) {
    return;
  }

  if (seen(id)) {
    Serial.printf("[relay] duplicate %s\n", id.c_str());
    queueAck(id, "ok", "{\"duplicate\":true}");
    return;
  }
  remember(id);

  String payloadJson;
  serializeJson(command["payload"], payloadJson);
  dispatch(id, type, payloadJson);
  doc.clear();
}

void Protocol::dispatch(const String &id, const String &type, const String &payload_json) {
  DynamicJsonDocument payloadDoc(512);
  if (payload_json.length() > 0 && payload_json != "null") {
    deserializeJson(payloadDoc, payload_json);
  }
  JsonObject payload = payloadDoc.as<JsonObject>();

  if (type == "issue_pin") {
    uint32_t ttl = payload["ttl_min"] | static_cast<uint32_t>(PIN_TTL_MIN);
    if (ttl < 1) {
      ttl = 1;
    }
    if (ttl > 1440) {
      ttl = 1440;
    }
    String pin;
    if (!store_->issue(static_cast<int>(ttl), pin)) {
      queueAck(id, "error", "{\"error\":\"ISSUE_FAILED\"}");
      return;
    }

    // The relay sends the PIN to Telegram. The PIN is never acknowledged,
    // persisted, logged, or included in telemetry by the relay.
    const bool sent = postPinNotification(pin, ttl, static_cast<uint32_t>(store_->expiresAt()));
    for (unsigned int i = 0; i < pin.length(); i++) {
      pin.setCharAt(i, '\0');
    }
    pin = "";

    String result = String("{\"issued\":true,\"expires_at\":") +
                    String(static_cast<uint32_t>(store_->expiresAt())) +
                    ",\"telegram_ok\":" + boolJson(sent) + "}";
    queueAck(id, "ok", result);
    Serial.printf("[pin] issued (telegram=%s)\n", sent ? "ok" : "failed");
    return;
  }

  if (type == "verify_pin") {
    const char *candidate = payload["pin"] | "";
    const PinStore::VerifyResult verdict = store_->verify(String(candidate));
    String result = String("{\"pin_ok\":") + boolJson(verdict.pin_ok) +
                    ",\"locked_out\":" + boolJson(verdict.locked_out) +
                    ",\"attempts_left\":" + String(verdict.attempts_left) + "}";
    queueAck(id, "ok", result);
    Serial.printf("[pin] verify ok=%d locked=%d\n", verdict.pin_ok, verdict.locked_out);
    return;
  }

  if (type == "unlock" || type == "emergency_unlock") {
    int duration = payload["duration_ms"] | UNLOCK_DEFAULT_MS;
    startActuation(id, duration);
    Serial.printf("[lock] %s %d ms\n", type == "emergency_unlock" ? "EMERGENCY" : "unlock", duration);
    return;
  }

  if (type == "revoke_pin") {
    store_->revoke();
    queueAck(id, "ok", "{\"revoked\":true}");
    Serial.println("[pin] revoked");
    return;
  }

  if (type == "clear_lockout") {
    store_->clearLockout();
    queueAck(id, "ok", "{\"cleared\":true}");
    Serial.println("[pin] lockout cleared");
    return;
  }

  if (type == "status") {
    const PinStatus status = store_->status();
    String result = String("{\"pin_active\":") + boolJson(status.pin_active) +
                    ",\"used\":" + boolJson(status.used) +
                    ",\"expired\":" + boolJson(status.expired) +
                    ",\"locked_out\":" + boolJson(status.locked_out) +
                    ",\"time_synced\":" + boolJson(status.time_synced) +
                    ",\"uptime_s\":" + String(millis() / 1000) +
                    ",\"rssi\":" + String(WiFi.RSSI()) + "}";
    queueAck(id, "ok", result);
    return;
  }

  queueAck(id, "error", "{\"error\":\"UNKNOWN_COMMAND\"}");
  Serial.printf("[relay] unknown command type %s\n", type.c_str());
}

bool Protocol::postPinNotification(const String &pin, uint32_t ttl_min, uint32_t expires_at) {
  DynamicJsonDocument document(256);
  document["pin"] = pin;
  document["ttl_min"] = ttl_min;
  document["expires_at"] = expires_at;
  String body;
  serializeJson(document, body);
  const int code = httpPostJson(relayBaseUrl() + "/api/v1/box/" + String(BOX_ID) + "/pin-notification", body);
  body = "";
  return code >= 200 && code < 300;
}

void Protocol::startActuation(const String &id, int duration_ms) {
  int duration = duration_ms;
  if (duration < UNLOCK_MIN_MS) {
    duration = UNLOCK_MIN_MS;
  }
  if (duration > UNLOCK_MAX_MS) {
    duration = UNLOCK_MAX_MS;
  }
  driveRelay(true);
  actuation_start_ = millis();
  actuation_duration_ = static_cast<uint32_t>(duration);
  actuation_id_ = id;
  state_ = State::ACTUATE;
}

void Protocol::updateActuation() {
  const uint32_t elapsed = millis() - actuation_start_;
  const uint32_t hard_cutoff = static_cast<uint32_t>(UNLOCK_MAX_MS + 500);
  if (elapsed >= actuation_duration_ || elapsed >= hard_cutoff) {
    driveRelay(false);
    String result = String("{\"actuated\":true,\"duration_ms\":") +
                    String(actuation_duration_) + "}";
    queueAck(actuation_id_, "ok", result);
  }
}

void Protocol::queueAck(const String &id, const char *status, const String &result_json) {
  ack_body_ = String("{\"command_id\":\"") + id + "\",\"status\":\"" + status +
              "\",\"result\":" + result_json + "}";
  ack_retries_ = 0;
  next_ack_ms_ = 0;
  state_ = State::ACK;
}

void Protocol::processAck() {
  if (millis() < next_ack_ms_) {
    return;
  }
  if (postAck(ack_body_)) {
    ack_body_ = "";
    state_ = State::POLL;
    return;
  }
  ack_retries_ = static_cast<uint8_t>(ack_retries_ + 1);
  if (ack_retries_ >= ACK_MAX_RETRIES) {
    Serial.println("[relay] ack failed permanently");
    ack_body_ = "";
    state_ = State::POLL;
    return;
  }
  next_ack_ms_ = millis() + (200UL << (ack_retries_ - 1));
}

bool Protocol::postAck(const String &body) {
  const int code = httpPostJson(ackUrl(), body);
  if (code >= 200 && code < 300) {
    return true;
  }
  Serial.printf("[relay] ack HTTP %d\n", code);
  return false;
}

bool Protocol::seen(const String &id) const {
  for (uint8_t i = 0; i < CMD_DEDUPE_SLOTS; i++) {
    if (dedupe_[i].length() > 0 && dedupe_[i] == id) {
      return true;
    }
  }
  return false;
}

void Protocol::remember(const String &id) {
  dedupe_[dedupe_index_] = id;
  dedupe_index_ = static_cast<uint8_t>((dedupe_index_ + 1) % CMD_DEDUPE_SLOTS);
}
