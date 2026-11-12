#include "pin_store.h"

#include <cstdio>
#include <cstring>
#include <esp_random.h>
#include <time.h>

#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>
#include <mbedtls/version.h>

namespace {

constexpr const char *NS = "smartbox";

bool derive(const String &pin, const uint8_t *salt, uint8_t *out) {
  int rc;
#if defined(MBEDTLS_VERSION_NUMBER) && MBEDTLS_VERSION_NUMBER >= 0x03000000
  rc = mbedtls_pkcs5_pbkdf2_hmac_ext(
      MBEDTLS_MD_SHA256,
      reinterpret_cast<const unsigned char *>(pin.c_str()),
      pin.length(),
      salt,
      PIN_SALT_LEN,
      PBKDF2_ITERATIONS,
      PIN_HASH_LEN,
      out);
#else
  // ESP-IDF's mbedTLS 2.28 uses a context-based PBKDF2 API.
  const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (md == nullptr) {
    return false;
  }
  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  if (mbedtls_md_setup(&ctx, md, 1) != 0) {
    mbedtls_md_free(&ctx);
    return false;
  }
  rc = mbedtls_pkcs5_pbkdf2_hmac(
      &ctx,
      reinterpret_cast<const unsigned char *>(pin.c_str()),
      pin.length(),
      salt,
      PIN_SALT_LEN,
      PBKDF2_ITERATIONS,
      PIN_HASH_LEN,
      out);
  mbedtls_md_free(&ctx);
#endif
  return rc == 0;
}

// Constant-time compare; do not use memcmp for secrets.
bool ct_equal(const uint8_t *a, const uint8_t *b, size_t length) {
  uint8_t diff = 0;
  for (size_t i = 0; i < length; i++) {
    diff |= static_cast<uint8_t>(a[i] ^ b[i]);
  }
  return diff == 0;
}

}  // namespace

void PinStore::begin() {
  prefs_.begin(NS, false);
  load();
}

uint64_t PinStore::nowEpoch() {
  time_t now = time(nullptr);
  if (now < 1600000000) {
    return 0;  // SNTP not synced; do not pretend expiry is enforced
  }
  return static_cast<uint64_t>(now);
}

void PinStore::load() {
  const size_t hash_len = prefs_.getBytesLength("pin_hash");
  const size_t salt_len = prefs_.getBytesLength("pin_salt");
  has_hash_ = (hash_len == PIN_HASH_LEN && salt_len == PIN_SALT_LEN);
  if (has_hash_) {
    prefs_.getBytes("pin_hash", hash_, PIN_HASH_LEN);
    prefs_.getBytes("pin_salt", salt_, PIN_SALT_LEN);
  } else {
    memset(hash_, 0, sizeof(hash_));
    memset(salt_, 0, sizeof(salt_));
  }
  created_ = prefs_.getULong64("pin_created", 0);
  expires_ = prefs_.getULong64("pin_expires", 0);
  used_ = prefs_.getUChar("pin_used", 0) != 0;
  fail_count_ = prefs_.getUChar("fail_count", 0);
  lockout_until_ = prefs_.getULong64("lockout_until", 0);
}

void PinStore::save() {
  if (has_hash_) {
    prefs_.putBytes("pin_hash", hash_, PIN_HASH_LEN);
    prefs_.putBytes("pin_salt", salt_, PIN_SALT_LEN);
  } else {
    prefs_.remove("pin_hash");
    prefs_.remove("pin_salt");
  }
  prefs_.putULong64("pin_created", created_);
  prefs_.putULong64("pin_expires", expires_);
  prefs_.putUChar("pin_used", used_ ? 1 : 0);
  prefs_.putUChar("fail_count", fail_count_);
  prefs_.putULong64("lockout_until", lockout_until_);
}

bool PinStore::issue(int ttl_min, String &pin_out) {
  if (ttl_min < 1) {
    ttl_min = 1;
  }
  if (ttl_min > 1440) {
    ttl_min = 1440;
  }

  // Rejection sampling to avoid modulo bias.
  uint32_t raw;
  do {
    raw = esp_random();
  } while (raw >= 4294000000UL);
  const uint32_t value = raw % 1000000UL;

  char buffer[PIN_LEN + 1];
  snprintf(buffer, sizeof(buffer), "%06lu", static_cast<unsigned long>(value));
  pin_out = String(buffer);
  memset(buffer, 0, sizeof(buffer));

  esp_fill_random(salt_, PIN_SALT_LEN);
#ifdef BENCHMARK_PBKDF2
  const uint32_t benchmark_start = micros();
#endif
  if (!derive(pin_out, salt_, hash_)) {
    memset(hash_, 0, sizeof(hash_));
    has_hash_ = false;
    return false;
  }
#ifdef BENCHMARK_PBKDF2
  Serial.printf("[crypto] PBKDF2 issue %lu ms\n",
                static_cast<unsigned long>((micros() - benchmark_start) / 1000));
#endif

  const uint64_t now = nowEpoch();
  created_ = now;
  expires_ = now > 0 ? now + static_cast<uint64_t>(ttl_min) * 60ULL : 0;
  used_ = false;
  fail_count_ = 0;
  lockout_until_ = 0;
  has_hash_ = true;
  save();
  return true;
}

PinStore::VerifyResult PinStore::verify(const String &candidate) {
  const uint64_t now = nowEpoch();
  if (!has_hash_) {
    return {false, false, MAX_ATTEMPTS};
  }
  if (lockout_until_ > now) {
    return {false, true, 0};
  }
  if (used_) {
    return {false, false, 0};
  }
  if (expires_ > 0 && now > expires_) {
    return {false, false, 0};
  }

  uint8_t computed[PIN_HASH_LEN];
#ifdef BENCHMARK_PBKDF2
  const uint32_t benchmark_start = micros();
#endif
  if (!derive(candidate, salt_, computed)) {
    memset(computed, 0, sizeof(computed));
    return {false, false, MAX_ATTEMPTS};
  }
#ifdef BENCHMARK_PBKDF2
  Serial.printf("[crypto] PBKDF2 verify %lu ms\n",
                static_cast<unsigned long>((micros() - benchmark_start) / 1000));
#endif
  const bool match = ct_equal(computed, hash_, PIN_HASH_LEN);
  memset(computed, 0, sizeof(computed));

  if (match) {
    used_ = true;
    fail_count_ = 0;
    save();
    return {true, false, MAX_ATTEMPTS};
  }

  fail_count_ = static_cast<uint8_t>(fail_count_ + 1);
  if (fail_count_ >= MAX_ATTEMPTS) {
    fail_count_ = 0;
    lockout_until_ = now + static_cast<uint64_t>(LOCKOUT_MIN) * 60ULL;
    save();
    return {false, true, 0};
  }
  save();
  return {false, false, MAX_ATTEMPTS - static_cast<int>(fail_count_)};
}

void PinStore::revoke() {
  memset(hash_, 0, sizeof(hash_));
  memset(salt_, 0, sizeof(salt_));
  has_hash_ = false;
  created_ = 0;
  expires_ = 0;
  used_ = false;
  fail_count_ = 0;
  lockout_until_ = 0;
  save();
}

void PinStore::clearLockout() {
  fail_count_ = 0;
  lockout_until_ = 0;
  save();
}

PinStatus PinStore::status() {
  const uint64_t now = nowEpoch();
  const bool expired = (expires_ > 0 && now > expires_);
  PinStatus state;
  state.pin_active = has_hash_ && !used_ && !expired;
  state.used = used_;
  state.expired = expired;
  state.locked_out = lockout_until_ > now;
  state.time_synced = now > 0;
  return state;
}
