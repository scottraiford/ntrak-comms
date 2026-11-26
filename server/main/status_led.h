#pragma once

#include "esp_err.h"

// The user LED as a health light:
//   breathing slowly (4 s, dim)   running, WiFi up, nobody talking
//   steady glow                   someone is talking through the server
//   quick blink                   no WiFi
//   dark                          not running (crashed, or still booting)
esp_err_t status_led_start(void);
