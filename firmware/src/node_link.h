#pragma once

#include <Arduino.h>

// Gateway side of the optional sensor-node link.
//
// The second board is a *node*: it owns its sensors and sends readings to this
// gateway over UART1. The gateway must work exactly the same when the node is
// absent, unplugged, or still booting, so this class never blocks and never
// touches the PIN, the relay or the Wi-Fi state.
//
// Frame (one line, LF terminated, ASCII):
//
//   N,<seq>,<temp_c>,<humidity>,<motion>,<sound_mv>,<crc8>\n
//   N,42,27.4,61.0,0,180,213\n
//
// sound_mv is the loudest peak-to-peak microphone swing in mV since the
// previous frame (KY-037 analog output). It is optional: a node that sends
// only four values still parses, and the gateway then reports 0.
//
// crc8 is CRC-8/ATM (polynomial 0x07, init 0x00) over every character before
// the final comma, i.e. over "N,42,27.4,61.0,0". Decimal text for the CRC.
// The gateway answers an accepted frame with:
//
//   A,<seq>,<crc8>\n        e.g. A,42,55
//
// The ACK lets the node retry a frame it did not see acknowledged (E4 node
// half). Duplicates are removed by seq: a repeated seq is re-ACKed but not
// counted as a delivery.
class NodeLink {
 public:
  struct Stats {
    uint32_t accepted = 0;    // unique, CRC-valid frames
    uint32_t duplicates = 0;  // repeated seq, re-ACKed only
    uint32_t corrupt = 0;     // bad CRC / malformed line
    uint32_t gaps = 0;        // missing seq numbers (sum of holes)
    uint32_t last_seq = 0;
    bool have_frame = false;
    bool online = false;
    uint32_t age_ms = 0;      // since the last accepted frame
    float delivery_pct = 100.0f;  // accepted / (accepted + gaps)
  };

  // At most one begin() per boot. Safe to call when the node is not wired.
  void begin();

  // Drain the UART and parse complete lines. Call from loop() only; it costs a
  // bounded number of bytes per call and never waits for a frame.
  void poll();

  bool online() const { return online_; }
  bool everSeen() const { return have_frame_; }
  uint32_t lastSeq() const { return last_seq_; }
  float tempC() const { return temp_c_; }
  float humidity() const { return humidity_; }
  bool motion() const { return motion_; }
  // Peak-to-peak microphone swing in mV (KY-037), 0 when the node omits it.
  int sound() const { return sound_; }
  uint32_t ageMs() const;
  Stats stats() const;

  // Default on. The node may ignore the ACK until its retry logic lands.
  void setAckEnabled(bool enabled) { ack_enabled_ = enabled; }

  // Bench check: send one known frame on TX. With a jumper from TX back to RX
  // the parser should accept it, which proves the UART without a second board.
  void sendTestFrame();

 private:
  void handleLine(const String &line);
  void sendAck(uint32_t seq);

  String line_;
  bool ack_enabled_ = true;

  bool have_frame_ = false;
  bool online_ = false;
  uint32_t accepted_ = 0;
  uint32_t duplicates_ = 0;
  uint32_t corrupt_ = 0;
  uint32_t gaps_ = 0;
  uint32_t last_seq_ = 0;
  uint32_t last_ok_ms_ = 0;
  float temp_c_ = 0.0f;
  float humidity_ = 0.0f;
  bool motion_ = false;
  int sound_ = 0;
};
