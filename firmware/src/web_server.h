#pragma once

// Starts the static phone terminal on port 80. The cloudflared tunnel routes
// "/" here and "/api" + "/admin" to the relay, so the phone gets one HTTPS
// origin without the board ever handling image bytes.
void web_server_start();
