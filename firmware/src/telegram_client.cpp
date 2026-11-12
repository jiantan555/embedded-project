#include "telegram_client.h"

#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <cstring>

#include "config.h"
#include "secrets.h"

namespace {

String escape_json(const String &input) {
  String output;
  output.reserve(input.length() + 8);
  for (size_t i = 0; i < input.length(); i++) {
    const char c = input[i];
    switch (c) {
      case '"':
        output += "\\\"";
        break;
      case '\\':
        output += "\\\\";
        break;
      case '\n':
        output += "\\n";
        break;
      case '\r':
        output += "\\r";
        break;
      case '\t':
        output += "\\t";
        break;
      default:
        if (static_cast<unsigned char>(c) >= 0x20) {
          output += c;
        }
        break;
    }
  }
  return output;
}

}  // namespace

bool telegram_send_message(const String &text) {
  if (strlen(TELEGRAM_BOT_TOKEN) == 0 || strlen(TELEGRAM_ADMIN_CHAT_ID) == 0) {
    return false;
  }

  WiFiClientSecure client;
  client.setTimeout(TELEGRAM_TIMEOUT_MS / 1000);
#if DEV_INSECURE_TLS
  client.setInsecure();
#elif defined(TELEGRAM_ROOT_CA)
  client.setCACert(TELEGRAM_ROOT_CA);
#else
#error "Define TELEGRAM_ROOT_CA in secrets.h or set DEV_INSECURE_TLS=1 for dev"
#endif

  HTTPClient http;
  const String url = String("https://api.telegram.org/bot") + TELEGRAM_BOT_TOKEN + "/sendMessage";
  if (!http.begin(client, url)) {
    return false;
  }
  http.setTimeout(TELEGRAM_TIMEOUT_MS);
  http.addHeader("Content-Type", "application/json");

  String body = String("{\"chat_id\":\"") + TELEGRAM_ADMIN_CHAT_ID + "\",\"text\":\"" +
                escape_json(text) + "\"}";
  const int code = http.POST(body);
  http.end();
  body = "";
  return code >= 200 && code < 300;
}
