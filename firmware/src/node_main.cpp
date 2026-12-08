// Sensor-node image for the classic ESP32 DevKit V1 (4 MB).
//
// Current state: DHT11 on GPIO4 provides real temperature and humidity. The PIR
// is optional on GPIO27; the current HC-SR501 module is damaged, so motion is 0
// until a replacement is fitted. The UART link, CRC, ACK, retry and gateway
// dedupe are already proven end to end.
//
// Wiring to the gateway (ESP32-S3, testbench image):
//
//   node GPIO17 (TX2) -> gateway GPIO13 (RX1)
//   node GPIO16 (RX2) <- gateway GPIO14 (TX1)
//   node GND          -- gateway GND          (GND only)
//
// DHT11: VCC -> 3V3, GND -> GND, DATA -> GPIO4 (10k pull-up to 3V3 if the
// sensor is bare; most 3-pin modules already have it).
//
// PIR (HC-SR501, optional): VCC -> VIN/5V, GND -> GND, OUT -> GPIO27.
// Hold the module with the component side facing you and the pins down:
// left = VCC, middle = OUT, right = GND. Verify with a meter before powering.
//
// Sound (KY-037, optional): GND -> GND, AO -> GPIO34, VCC -> GPIO33.
// The DevKit has a single 3V3 pin and the DHT11 already owns it, so GPIO33 is
// driven HIGH as a 3.3 V rail for the module (it draws only a few mA: LM393,
// electret and the indicator LED). That keeps AO inside the ADC range; a 5 V
// supply would idle AO at 2.5 V and can swing it past 3.3 V, which would need
// a divider before GPIO34.
// Pin order with the mic facing you and the pins down is AO, GND, VCC, D0 on
// most clones, so meter it first. D0 is left unconnected; the frame carries the
// peak-to-peak swing in mV, which is a loudness reading rather than a fixed
// digital threshold.
//
// Frame: N,<seq>,<temp>,<hum>,<motion>,<sound_mv>,<crc8>   (CRC-8/ATM over the body)
// ACK:   A,<seq>,<crc8>
//
// Upload:  pio run -d firmware -e node -t upload
// Monitor: pio device monitor -e node -b 115200
//
// Serial commands: S = pause/resume sending, R = reset counters, D = DHT read,
// P = PIR pin diagnostic, M = 10 s sound meter.

#include <Arduino.h>
#include <DHT.h>

namespace {

constexpr uint8_t NODE_UART_RX = 16;   // Serial2 RX, from gateway TX (GPIO14)
constexpr uint8_t NODE_UART_TX = 17;   // Serial2 TX, to gateway RX (GPIO13)
constexpr uint8_t NODE_DHT_PIN = 4;    // DHT11 DATA
constexpr uint8_t NODE_PIR_PIN = 27;   // HC-SR501 OUT (optional)
constexpr uint8_t NODE_SOUND_PIN = 34; // KY-037 AO (ADC1 ch6, input-only)
constexpr uint8_t NODE_SOUND_VCC = 33; // KY-037 VCC: GPIO33 driven HIGH (3.3 V)
constexpr uint32_t NODE_BAUD = 115200;
constexpr uint8_t NODE_LED = 2;        // onboard LED on most DevKit V1 boards
constexpr uint32_t FRAME_PERIOD_MS = 2000;
constexpr uint32_t ACK_TIMEOUT_MS = 400;
constexpr uint8_t MAX_SENDS = 3;
constexpr uint32_t PIR_WARMUP_MS = 30000;  // HC-SR501 needs 30-60 s to settle
constexpr uint8_t SOUND_BURST = 8;         // ADC samples per loop() pass
constexpr int SOUND_METER_MS = 10000;      // how long the M diagnostic runs

DHT dht(NODE_DHT_PIN, DHT11);

uint32_t seq = 0;
uint32_t sends = 0;
uint32_t acked = 0;
uint32_t retries = 0;
uint32_t failed = 0;
bool paused = false;
bool pir_motion = false;
// Loudest peak-to-peak swing (mV) seen since the last frame went out. Idle
// electret noise sits around 20-40 mV; a hand clap or speech reaches hundreds.
int sound_peak_mv = 0;
bool dht_valid = false;
float dht_temp = 0.0f;
float dht_hum = 0.0f;
uint32_t boot_ms = 0;
uint32_t last_dht_fail_log = 0;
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

void updatePir() {
  const bool now = digitalRead(NODE_PIR_PIN) == HIGH;
  if (now != pir_motion) {
    pir_motion = now;
    const bool warming = (millis() - boot_ms) < PIR_WARMUP_MS;
    Serial.printf("[pir] GPIO%d -> %s%s\n", NODE_PIR_PIN,
                  pir_motion ? "HIGH (motion)" : "LOW (idle)",
                  warming ? "  [warm-up]" : "");
  }
  digitalWrite(NODE_LED, pir_motion ? HIGH : LOW);
}

// KY-037 analog output idles near VCC/2 and swings with the microphone. Eight
// calibrated ADC reads per pass cost roughly 1 ms, which keeps the 2 s frame
// cadence intact while still catching a short clap. The frame carries the
// loudest swing since the last send, so a 0.5 Hz frame is not a coin flip.
void updateSound() {
  int lo = 4096;
  int hi = 0;
  for (uint8_t i = 0; i < SOUND_BURST; i++) {
    const int mv = analogReadMilliVolts(NODE_SOUND_PIN);
    if (mv < lo) lo = mv;
    if (mv > hi) hi = mv;
  }
  if (hi - lo > sound_peak_mv) {
    sound_peak_mv = hi - lo;
  }
}

// Menu M: live meter so the sensor can be judged without a frame round trip.
// Menu L: which ADC pin is the microphone actually on? One pin per line with
// its DC bias and peak-to-peak swing; the one that jumps on a clap is live.
void printAdcScan() {
  const uint8_t pins[] = {32, 34, 35, 36, 39};
  pinMode(NODE_SOUND_VCC, OUTPUT);
  digitalWrite(NODE_SOUND_VCC, HIGH);
  Serial.printf("[scan] VCC rail GPIO%d digital=%d (1 = driven high, 0 = loaded/shorted)\n",
                NODE_SOUND_VCC, digitalRead(NODE_SOUND_VCC));
  Serial.println("[scan] ADC1 pins: dc = average, pp = peak-to-peak over 20 ms");
  for (const uint8_t pin : pins) {
    pinMode(pin, INPUT);
    int lo = 4096;
    int hi = 0;
    long sum = 0;
    int count = 0;
    const uint32_t start = millis();
    while (millis() - start < 20) {
      const int mv = analogReadMilliVolts(pin);
      if (mv < lo) lo = mv;
      if (mv > hi) hi = mv;
      sum += mv;
      count++;
    }
    Serial.printf("[scan] GPIO%-2d dc=%4d mV pp=%3d mV\n", pin,
                  count ? static_cast<int>(sum / count) : 0, hi - lo);
  }
  digitalWrite(NODE_SOUND_VCC, HIGH);  // ADC reads must not leave the rail off
  Serial.println("[scan] the live microphone is the pin whose pp jumps when you clap");
}

void printSoundDiagnostic() {
  Serial.printf("[sound] KY-037 AO=GPIO%d, %d s meter (pp mV, DC bias)\n",
                NODE_SOUND_PIN, SOUND_METER_MS / 1000);
  const uint32_t start = millis();
  int loudest = 0;
  int dc_min = 4096;
  int dc_max = 0;
  while (millis() - start < SOUND_METER_MS) {
    const uint32_t window = millis();
    int lo = 4096;
    int hi = 0;
    long sum = 0;
    int count = 0;
    while (millis() - window < 20) {
      const int mv = analogReadMilliVolts(NODE_SOUND_PIN);
      if (mv < lo) lo = mv;
      if (mv > hi) hi = mv;
      sum += mv;
      count++;
    }
    const int pp = hi - lo;
    const int avg = count ? static_cast<int>(sum / count) : 0;
    if (pp > loudest) loudest = pp;
    if (avg < dc_min) dc_min = avg;
    if (avg > dc_max) dc_max = avg;
    const int bars = pp / 20;
    String meter;
    for (int i = 0; i < bars && i < 50; i++) {
      meter += '#';
    }
    Serial.printf("[sound] %4d mV dc=%4d |%-50s|\n", pp, avg, meter.c_str());
  }
  // The DC bias varies by clone (this one sits near 165 mV, others near
  // VCC/2), so peak-to-peak is the reading that means something: idle noise
  // stays at 10-40 mV and a clap or speech nearby jumps into the hundreds.
  Serial.printf("[sound] loudest %d mV, dc %d-%d mV; idle pp is 10-40, a nearby clap is 100+\n",
                loudest, dc_min, dc_max);
}

void updateDht() {
  const float t = dht.readTemperature();
  const float h = dht.readHumidity();
  if (!isnan(t) && !isnan(h)) {
    dht_temp = t;
    dht_hum = h;
    dht_valid = true;
  } else if (millis() - last_dht_fail_log > 10000) {
    last_dht_fail_log = millis();
    Serial.println("[dht] read failed (GPIO4, 3V3, GND, pull-up?)");
  }
}

void printDht() {
  const float t = dht.readTemperature();
  const float h = dht.readHumidity();
  Serial.printf("[dht] t=%.1f h=%.1f %s\n", t, h,
                (isnan(t) || isnan(h)) ? "FAIL" : "OK");
}

void sendFrame() {
  seq++;
  const int motion = pir_motion ? 1 : 0;
  const int soundFrame = sound_peak_mv;
  const float temp = dht_valid ? dht_temp : 0.0f;
  const float hum = dht_valid ? dht_hum : 0.0f;
  const String body = "N," + String(seq) + "," + String(temp, 1) + "," +
                      String(hum, 1) + "," + String(motion) + "," +
                      String(soundFrame);
  const uint8_t crc = crc8(body.c_str(), body.length());
  sound_peak_mv = 0;  // next frame reports the next interval only

  bool ok = false;
  for (uint8_t attempt = 1; attempt <= MAX_SENDS && !ok; attempt++) {
    Serial2.printf("%s,%u\n", body.c_str(), static_cast<unsigned>(crc));
    sends++;
    ok = waitForAck(seq, ACK_TIMEOUT_MS);
    if (ok) {
      acked++;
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
    Serial.printf("[node] seq=%lu acked temp=%.1f hum=%.1f motion=%d sound=%d%s  sent=%lu acked=%lu retries=%lu failed=%lu\n",
                  static_cast<unsigned long>(seq), temp, hum, motion, soundFrame,
                  dht_valid ? "" : " [DHT not ready]",
                  static_cast<unsigned long>(sends), static_cast<unsigned long>(acked),
                  static_cast<unsigned long>(retries), static_cast<unsigned long>(failed));
  }
}

void printPirDiagnostic() {
  const int raw = digitalRead(NODE_PIR_PIN);
  pinMode(NODE_PIR_PIN, INPUT_PULLUP);
  Serial.println("[pir-diag] charging through the internal pull-up (~45k), 3 s:");
  for (int i = 1; i <= 10; i++) {
    delay(300);
    Serial.printf("[pir-diag] up t=%dms %dmV\n", i * 300,
                  analogReadMilliVolts(NODE_PIR_PIN));
  }
  const int up = digitalRead(NODE_PIR_PIN);
  const int up_mv = analogReadMilliVolts(NODE_PIR_PIN);
  pinMode(NODE_PIR_PIN, INPUT_PULLDOWN);
  delay(300);
  const int down = digitalRead(NODE_PIR_PIN);
  const int down_mv = analogReadMilliVolts(NODE_PIR_PIN);
  Serial.printf("[pir-diag] raw=%d up=%d/%dmV down=%d/%dmV\n", raw, up, up_mv, down,
                down_mv);
  Serial.println("[pir-diag] flat ~0mV = short; rising toward 3300mV = no hard short");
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
    } else if (c == 'P' || c == 'p') {
      printPirDiagnostic();
    } else if (c == 'D' || c == 'd') {
      printDht();
    } else if (c == 'M' || c == 'm') {
      printSoundDiagnostic();
    } else if (c == 'L' || c == 'l') {
      printAdcScan();
    }
  }
}

}  // namespace

void setup() {
  pinMode(NODE_LED, OUTPUT);
  digitalWrite(NODE_LED, LOW);
  pinMode(NODE_PIR_PIN, INPUT_PULLDOWN);
  pinMode(NODE_SOUND_PIN, INPUT);  // ADC input, driven by the module
  pinMode(NODE_SOUND_VCC, OUTPUT); // module supply: GPIO33 as a 3.3 V rail
  digitalWrite(NODE_SOUND_VCC, HIGH);
  analogReadResolution(12);
  boot_ms = millis();
  Serial.begin(115200);  // CP2102 USB console (UART0)
  delay(300);
  dht.begin();
  Serial2.begin(NODE_BAUD, SERIAL_8N1, NODE_UART_RX, NODE_UART_TX);
  Serial.println();
  Serial.println("=== SENSOR NODE — DHT11 + OPTIONAL PIR ===");
  Serial.printf("[node] chip=%s\n", ESP.getChipModel());
  Serial.printf("[node] Serial2 TX=GPIO%d RX=GPIO%d %d 8N1\n", NODE_UART_TX, NODE_UART_RX,
                NODE_BAUD);
  Serial.printf("[node] DHT11 DATA=GPIO%d (VCC=3V3, GND=GND)\n", NODE_DHT_PIN);
  Serial.printf("[node] PIR OUT=GPIO%d (optional; current module not fitted)\n",
                NODE_PIR_PIN);
  Serial.printf("[node] KY-037 AO=GPIO%d VCC=GPIO%d (GPIO rail keeps AO inside the ADC range)\n",
                NODE_SOUND_PIN, NODE_SOUND_VCC);
  Serial.println("[node] wire TX2(17) -> gateway GPIO13, RX2(16) <- gateway GPIO14, GND-GND");
  Serial.println("[node] S pauses, R resets, D = DHT read, P = PIR diagnostic, M = sound meter, L = ADC scan");
}

void loop() {
  handleConsole();
  updatePir();
  updateSound();
  if (paused) {
    delay(50);
    return;
  }
  static uint32_t next_frame = 0;
  if (static_cast<int32_t>(millis() - next_frame) >= 0) {
    next_frame = millis() + FRAME_PERIOD_MS;
    updateDht();
    sendFrame();
  }
  delay(10);
}
