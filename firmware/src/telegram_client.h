#pragma once

#include <Arduino.h>

// Sends a text message to the configured admin chat. Never log the URL
// (it contains the bot token) or the message body (it may contain the PIN).
bool telegram_send_message(const String &text);
