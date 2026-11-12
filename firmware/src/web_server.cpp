#include "web_server.h"

#include <Arduino.h>
#include <WebServer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "web_assets.h"

namespace {

WebServer server(80);
bool started = false;

void sendAsset(const char *content_type, const char *content) {
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("X-Content-Type-Options", "nosniff");
  server.sendHeader("Referrer-Policy", "no-referrer");
  server.send_P(200, content_type, content);
}

void handleRoot() {
  sendAsset("text/html; charset=utf-8", INDEX_HTML);
}

void handleAppJs() {
  sendAsset("application/javascript; charset=utf-8", APP_JS);
}

void handleStyle() {
  sendAsset("text/css; charset=utf-8", STYLE_CSS);
}

void handleFavicon() {
  server.send(204);
}

void handleNotFound() {
  server.sendHeader("Cache-Control", "no-store");
  server.send(404, "text/plain; charset=utf-8", "Not found");
}

void webTask(void *parameter) {
  (void)parameter;
  for (;;) {
    server.handleClient();
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}

}  // namespace

void web_server_start() {
  if (started) {
    return;
  }
  started = true;

  server.on("/", HTTP_GET, handleRoot);
  server.on("/index.html", HTTP_GET, handleRoot);
  server.on("/app.js", HTTP_GET, handleAppJs);
  server.on("/style.css", HTTP_GET, handleStyle);
  server.on("/favicon.ico", HTTP_GET, handleFavicon);
  server.onNotFound(handleNotFound);
  server.begin();

  xTaskCreatePinnedToCore(webTask, "web", 8192, nullptr, 1, nullptr, 0);
  Serial.println("[web] static terminal on :80");
}
