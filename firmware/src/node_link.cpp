#include "node_link.h"

#include "testbench_pins.h"

namespace {

const size_t NODE_LINE_MAX = 96;  // a frame is ~30 bytes; cap a stuck sender
const int NODE_DRAIN_MAX = 128;   // bytes per poll(): bounded, never a busy wait

uint8_t crc8(const char *data, size_t len) {
  uint8_t crc = 0x00;
  for (size_t i = 0; i < len; i++) {
    crc ^= static_cast<uint8_t>(data[i]);
    for (uint8_t bit = 0; bit < 8; bit++) {
      crc = (crc & 0x80) ? static_cast<uint8_t>((crc << 1) ^ 0x07)
                         : static_cast<uint8_t>(crc << 1);
    }
  }
  return crc;
}

}  // namespace

void NodeLink::begin() {
  // UART1 on the S3. GPIO13/14 are free in testbench_pins.h; the USB console
  // stays on UART0 so flashing and logs keep working while the node is wired.
  Serial1.begin(TB_NODE_BAUD, SERIAL_8N1, TB_NODE_RX, TB_NODE_TX);
  line_.reserve(NODE_LINE_MAX);
  Serial.printf("[node] UART1 RX=GPIO%d TX=GPIO%d %d 8N1 (optional)\n", TB_NODE_RX,
                TB_NODE_TX, TB_NODE_BAUD);
}

uint32_t NodeLink::ageMs() const {
  if (!have_frame_) {
    return UINT32_MAX;
  }
  return millis() - last_ok_ms_;
}

NodeLink::Stats NodeLink::stats() const {
  Stats s;
  s.accepted = accepted_;
  s.duplicates = duplicates_;
  s.corrupt = corrupt_;
  s.gaps = gaps_;
  s.last_seq = last_seq_;
  s.have_frame = have_frame_;
  s.online = online_;
  s.age_ms = ageMs();
  const uint32_t total = accepted_ + gaps_;
  s.delivery_pct = total ? (100.0f * static_cast<float>(accepted_) / static_cast<float>(total))
                         : 100.0f;
  return s;
}

void NodeLink::poll() {
  int budget = NODE_DRAIN_MAX;
  while (Serial1.available() > 0 && budget-- > 0) {
    const char c = static_cast<char>(Serial1.read());
    if (c == '\r') {
      continue;
    }
    if (c == '\n') {
      if (line_.length() > 0) {
        handleLine(line_);
        line_ = "";
      }
      continue;
    }
    if (line_.length() < NODE_LINE_MAX) {
      line_ += c;
    } else {
      // A sender stuck mid-line must not grow the buffer or wedge the parser.
      line_ = "";
      corrupt_++;
    }
  }

  const bool now_online =
      have_frame_ && (millis() - last_ok_ms_ <= TB_NODE_TIMEOUT_MS);
  if (online_ && !now_online) {
    Serial.printf("[node] offline (no frame for %lu ms)\n",
                  static_cast<unsigned long>(ageMs()));
  } else if (!online_ && now_online) {
    Serial.printf("[node] online seq=%lu\n", static_cast<unsigned long>(last_seq_));
  }
  online_ = now_online;
}

void NodeLink::handleLine(const String &line) {
  if (!line.startsWith("N,")) {
    // Not a node frame. A node boot banner or debug text is not corruption;
    // ignore it silently so the counters mean something.
    return;
  }

  const int last_comma = line.lastIndexOf(',');
  if (last_comma <= 0) {
    corrupt_++;
    return;
  }
  const String body = line.substring(0, last_comma);
  const uint8_t want_crc = static_cast<uint8_t>(strtoul(line.substring(last_comma + 1).c_str(),
                                                        nullptr, 10));
  if (crc8(body.c_str(), body.length()) != want_crc) {
    corrupt_++;
    return;
  }

  unsigned long seq = 0;
  float temp_c = 0.0f;
  float humidity = 0.0f;
  int motion = 0;
  int sound = 0;
  const int parsed = sscanf(body.c_str(), "N,%lu,%f,%f,%d,%d", &seq, &temp_c, &humidity,
                            &motion, &sound);
  if (parsed < 4) {
    corrupt_++;
    return;
  }
  if (parsed < 5) sound = 0;  // older node image without the microphone
  if (motion != 0 && motion != 1) {
    corrupt_++;
    return;
  }
  if (sound < 0 || sound > 3300) {
    corrupt_++;
    return;
  }

  const uint32_t seq32 = static_cast<uint32_t>(seq);

  // A node reboot restarts seq near 0. A small backward jump is a duplicate;
  // a large one is a reboot, and the delivery-rate window starts again.
  if (have_frame_ && seq32 <= last_seq_) {
    if (last_seq_ - seq32 > 100) {
      Serial.printf("[node] seq reset %lu -> %lu (node rebooted)\n",
                    static_cast<unsigned long>(last_seq_), static_cast<unsigned long>(seq32));
      accepted_ = 0;
      gaps_ = 0;
      duplicates_ = 0;
    } else {
      duplicates_++;
      sendAck(seq32);
      return;
    }
  }

  if (have_frame_ && seq32 > last_seq_ + 1) {
    gaps_ += seq32 - last_seq_ - 1;
  }
  accepted_++;
  last_seq_ = seq32;
  last_ok_ms_ = millis();
  have_frame_ = true;
  temp_c_ = temp_c;
  humidity_ = humidity;
  motion_ = motion != 0;
  sound_ = sound;

  Serial.printf("[node] seq=%lu temp=%.1f hum=%.1f motion=%d sound=%d\n",
                static_cast<unsigned long>(seq32), temp_c, humidity, motion, sound);
  sendAck(seq32);
}

void NodeLink::sendAck(uint32_t seq) {
  if (!ack_enabled_) {
    return;
  }
  const String body = "A," + String(seq);
  Serial1.printf("%s,%u\n", body.c_str(), static_cast<unsigned>(crc8(body.c_str(), body.length())));
}

void NodeLink::sendTestFrame() {
  // A fixed, high seq so a loopback frame cannot be mistaken for real node
  // traffic if someone presses T while the node is also connected.
  const String body = "N,900001,25.0,50.0,0";
  Serial1.printf("%s,%u\n", body.c_str(), static_cast<unsigned>(crc8(body.c_str(), body.length())));
  Serial.println("[node] test frame sent on TX (jumper TX->RX to see it come back)");
}
