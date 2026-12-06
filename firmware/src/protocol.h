#pragma once

#include <Arduino.h>

#include "pin_store.h"

// Handles relay long-polling, command dispatch, dedupe, actuation and acks.
// The actuation window is a millis() state machine; no blocking delay() is
// used while the solenoid is energised.
class Protocol {
 public:
  void begin(PinStore *store);
  void tick();

  // Long-poll window. The headless image keeps the compile-time 20 s; the
  // demo shortens it so a keypress is not stranded inside a blocking GET.
  void setPollWait(uint8_t seconds);

  // Runtime relay origin. The demo can store a different laptop IP in NVS when
  // the workplace LAN changes, without rebuilding the image.
  void setBaseUrl(const String &base);

  // Best-effort telemetry POST. Never blocks longer than a few seconds and
  // silently gives up when the relay is unreachable: reporting must not
  // delay a queued command or an actuation cutoff.
  bool postTelemetry(const String &json);

  // True while the solenoid window is open. The sensor layer uses the rising
  // edge to excuse the lid opening that follows a commanded unlock.
  bool actuating() const { return state_ == State::ACTUATE; }

 private:
  enum class State { POLL, ACTUATE, ACK };

  PinStore *store_ = nullptr;
  State state_ = State::POLL;

  // Actuation state
  uint32_t actuation_start_ = 0;
  uint32_t actuation_duration_ = 0;
  String actuation_id_;

  // Ack state
  String ack_body_;
  uint8_t ack_retries_ = 0;
  uint32_t next_ack_ms_ = 0;

  // Dedupe ring
  String dedupe_[CMD_DEDUPE_SLOTS];
  uint8_t dedupe_index_ = 0;

  uint8_t poll_wait_s_ = POLL_WAIT_S;
  String base_url_;  // empty -> API_BASE from secrets.h

  void poll();
  void dispatch(const String &id, const String &type, const String &payload_json);
  void startActuation(const String &id, int duration_ms);
  void updateActuation();
  void processAck();
  void queueAck(const String &id, const char *status, const String &result_json);

  bool postAck(const String &body);
  bool postPinNotification(const String &pin, uint32_t ttl_min, uint32_t expires_at);
  int httpGet(const String &url, String &response);
  int httpPostJson(const String &url, const String &body,
                   uint32_t timeout_ms = HTTP_TIMEOUT_MS);

  bool seen(const String &id) const;
  void remember(const String &id);
};
