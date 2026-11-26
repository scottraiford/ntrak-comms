#pragma once

#include <stdbool.h>
#include "esp_err.h"

// The user LED as a health light:
//   breathing slowly (4 s, dim)   running, WiFi up, nobody talking
//   steady glow                   someone is talking through the server
//   slow blink (1 s)              no WiFi; the setup network ntrak-server-XXXX is open
//   quick blink                   no WiFi yet
//   dark                          not running - or the Status light setting is Off
esp_err_t status_led_start(bool enabled);
