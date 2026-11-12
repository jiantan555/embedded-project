#pragma once

#include <Arduino.h>
#include <Preferences.h>

#include "config.h"

struct PinStatus {
  bool pin_active;
  bool used;
  bool expired;
  bool locked_out;
  bool time_synced;
};

class PinStore {
 public:
  struct VerifyResult {
    bool pin_ok;
    bool locked_out;
    int attempts_left;
  };

  void begin();

  // Generates a 6-digit PIN, hashes it with PBKDF2, persists hash+salt.
  // The caller owns the plaintext and must clear it after delivery.
  bool issue(int ttl_min, String &pin_out);

  VerifyResult verify(const String &candidate);
  void revoke();
  void clearLockout();

  PinStatus status();
  bool hasPin() const { return has_hash_; }
  uint64_t expiresAt() const { return expires_; }
  bool timeSynced() const { return nowEpoch() > 0; }

 private:
  Preferences prefs_;
  uint8_t hash_[PIN_HASH_LEN] = {0};
  uint8_t salt_[PIN_SALT_LEN] = {0};
  bool has_hash_ = false;
  uint64_t created_ = 0;
  uint64_t expires_ = 0;
  bool used_ = false;
  uint8_t fail_count_ = 0;
  uint64_t lockout_until_ = 0;

  void load();
  void save();
  static uint64_t nowEpoch();
};
