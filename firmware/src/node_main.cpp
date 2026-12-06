// Link-test sender for the sensor node (classic ESP32 DevKit V1, 4 MB).
//
// This image is NOT the finished node. It sends synthetic frame values so the
// UART link, CRC, ACK, retry and gateway dedupe can be proven end to end
// before any sensor is wired. Do not present its values as measurements.
//
// Wiring to the gateway (ESP32-S3, testbench image):
//
//   node GPIO17 (TX2) -> gateway GPIO13 (RX1)
//   node GPIO16 (RX2) <- gateway GPIO14 (TX1)
//   node GND          -- gateway GND          (GND only)
//
// Frame: N,<seq>,<temp>,<hum>,<motion>,<crc8>   (CRC-8/ATM over the body)
// ACK:   A,<seq>,<crc8>
//
// Upload:  pio run -d firmware -e node -t upload
// Monitor: pio device monitor -e node -b 115200
//
// Serial commands: S = pause/resume sending, R = reset counters.

#include <Arduino.h>

namespace {

constexpr uint8_t NODE_UART_RX = 16;   // Serial2 RX, from gateway TX (GPIO14)
constexpr uint8_t NODE_UART_TX = 17;   // Serial2 TX, to gateway RX (GPIO13)
constexpr uint32_t NODE_BAUD = 115200;
constexpr uint8_t NODE_LED = 2;        // onboard LED on most DevKit V1 boards
constexpr uint32_t FRAME_PERIOD_MS = 2000;
constexpr uint32_t ACK_TIMEOUT_MS = 400;
constexpr uint8_t MAX_SENDS = 3;

uint32_t seq = 0;
uint32_t sends = 0;
uint32_t acked = 0;
uint32_t retries = 0;
uint32_t failed = 0;
bool paused = false;
String rx_line;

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

// Read one complete ACK line and check seq + CRC. Non-matching lines are
// discarded. The timeout is the retry timer: silence means "send again".
bool waitForAck(uint32_t want_seq, uint32_t timeout_ms) {
  const uint32_t start = millis();
  while (millis() - start < timeout_ms) {
    while (Serial2.available() > 0) {
      const char c = static_cast<char>(Serial2.read());
      if (c == '\r') {
        continue;
      }
      if (c == '\n') {
        if (rx_line.startsWith("A,")) {
          const int last = rx_line.lastIndexOf(',');
          if (last > 0) {
            const String body = rx_line.substring(0, last);
            const uint8_t want_crc =
                static_cast<uint8_t>(strtoul(rx_line.substring(last + 1).c_str(), nullptr, 10));
            unsigned long ack_seq = 0;
            if (crc8(body.c_str(), body.length()) == want_crc &&
                sscanf(body.c_str(), "A,%lu", &ack_seq) == 1 &&
                static_cast<uint32_t>(ack_seq) == want_seq) {
              rx_line = "";
              return true;
            }
          }
        }
        rx_line = "";
      } else if (rx_line.length() < 64) {
        rx_line += c;
      } else {
        rx_line = "";
      }
    }
    delay(5);
  }
  return false;
}

void sendFrame() {
  seq++;
  // Synthetic values: clearly marked in the serial log. The motion bit
  // alternates so the gateway's motion parsing is exercised too.
  const int motion = (seq / 4) % 2;
  const String body = "N," + String(seq) + ",25.0,50.0," + String(motion);
  const uint8_t crc = crc8(body.c_str(), body.length());

  bool ok = false;
  for (uint8_t attempt = 1; attempt <= MAX_SENDS && !ok; attempt++) {
    Serial2.printf("%s,%u\n", body.c_str(), static_cast<unsigned>(crc));
    sends++;
    ok = waitForAck(seq, ACK_TIMEOUT_MS);
    if (ok) {
      acked++;
      digitalWrite(NODE_LED, !digitalRead(NODE_LED));
    } else if (attempt < MAX_SENDS) {
      retries++;
      Serial.printf("[node] seq %lu no ack, retry %u/%u\n",
                    static_cast<unsigned long>(seq), attempt, MAX_SENDS);
    }
  }
  if (!ok) {
    failed++;
    Serial.printf("[node] seq %lu FAILED after %u sends (check gateway menu X)\n",
                  static_cast<unsigned long>(seq), MAX_SENDS);
  } else {
    Serial.printf("[node] seq=%lu [synthetic] acked  sent=%lu acked=%lu retries=%lu failed=%lu\n",
                  static_cast<unsigned long>(seq), static_cast<unsigned long>(sends),
                  static_cast<unsigned long>(acked), static_cast<unsigned long>(retries),
                  static_cast<unsigned long>(failed));
  }
}

void handleConsole() {
  while (Serial.available() > 0) {
    const char c = static_cast<char>(Serial.read());
    if (c == 'S' || c == 's') {
      paused = !paused;
      Serial.printf("[node] sending %s\n", paused ? "PAUSED" : "resumed");
    } else if (c == 'R' || c == 'r') {
      sends = acked = retries = failed = 0;
      seq = 0;
      Serial.println("[node] counters and seq reset");
    }
  }
}

}  // namespace

void setup() {
  pinMode(NODE_LED, OUTPUT);
  digitalWrite(NODE_LED, LOW);
  Serial.begin(115200);  // CP2102 USB console (UART0)
  delay(300);
  Serial2.begin(NODE_BAUD, SERIAL_8N1, NODE_UART_RX, NODE_UART_TX);
  Serial.println();
  Serial.println("=== SENSOR NODE — LINK TEST SENDER (synthetic values) ===");
  Serial.printf("[node] chip=%s\n", ESP.getChipModel());
  Serial.printf("[node] Serial2 TX=GPIO%d RX=GPIO%d %d 8N1\n", NODE_UART_TX, NODE_UART_RX,
                NODE_BAUD);
  Serial.println("[node] wire TX2(17) -> gateway GPIO13, RX2(16) <- gateway GPIO14, GND-GND");
  Serial.println("[node] S pauses, R resets; values are NOT real measurements");
}

void loop() {
  handleConsole();
  if (paused) {
    delay(50);
    return;
  }
  static uint32_t next_frame = 0;
  if (static_cast<int32_t>(millis() - next_frame) >= 0) {
    next_frame = millis() + FRAME_PERIOD_MS;
    sendFrame();
  }
  delay(10);
}
