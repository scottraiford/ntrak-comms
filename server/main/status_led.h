#pragma once

#include <stdbool.h>
#include "esp_err.h"

// The user LED as a health light (docs/server.md, "The LED and the button"):
//   breathing slowly (4 s, dim)   running, WiFi up, nobody talking
//   steady glow                   someone is talking through the server
//   two quick pulses every 2 s    firmware upload is open (the button was held)
//   slow blink (1 s)              the setup network ntrak-server-XXXX is open (no WiFi,
//                                 or the button's very long hold)
//   quick blink                   no WiFi yet
//   dark                          not running - or the Status light setting is Off
// Sequences a person asked for with the button play over any of these, even with
// the Status light setting Off: the address's last number, digit by digit, and
// the flashes that mark each hold threshold.
esp_err_t status_led_start(bool enabled);

// "228": 2 blinks, a pause, 2, a pause, 8; a 0 is one long blink.
void status_led_digits(const char *digits);
// n quick flashes: a hold threshold was reached.
void status_led_flash(int n);
