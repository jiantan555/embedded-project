#pragma once

// Hardware / safety
#ifndef RELAY_PIN
#define RELAY_PIN 18               // the bench build overrides this to its own pin
#endif
#define RELAY_ACTIVE_LOW 1          // bench-verify before trusting; wrong = unlocked at boot
#define UNLOCK_MIN_MS 1000
#define UNLOCK_MAX_MS 8000
#define UNLOCK_DEFAULT_MS 5000

// PIN policy
#define PIN_LEN 6
#define PIN_TTL_MIN 120
#define MAX_ATTEMPTS 3
#define LOCKOUT_MIN 5
#define PBKDF2_ITERATIONS 10000
#define PIN_SALT_LEN 16
#define PIN_HASH_LEN 32

// Transport
#define POLL_WAIT_S 20
#define HTTP_TIMEOUT_MS 30000
#define TELEGRAM_TIMEOUT_MS 10000
#define ACK_MAX_RETRIES 5
#define CMD_DEDUPE_SLOTS 8

// WiFi / time
#define WIFI_CONNECT_TIMEOUT_MS 30000
#define WIFI_RETRY_MS 5000
#define SNTP_WAIT_MS 15000

// TLS: define DEV_INSECURE_TLS=1 in secrets.h only for local development.
// Production must pin a CA (RELAY_ROOT_CA / TELEGRAM_ROOT_CA).
