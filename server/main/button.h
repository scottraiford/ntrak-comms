#pragma once

#include "esp_err.h"

// The XIAO's BOOT button, read once the firmware runs (docs/server.md, "The LED
// and the button"). It acts when released, on how long it was held; the LED
// marks each threshold as it is reached, so you know when to let go:
//   under BUTTON_SHORT_MS      the LED blinks the address's last number
//   BUTTON_LONG_MS or more     firmware upload opens for WEB_OTA_OPEN_S
//   BUTTON_VERY_LONG_MS or more  the setup network opens for NET_AP_FORCE_S, even with
//                              WiFi up (upload does not open)
// A release between the short and long thresholds does nothing. Held while the
// chip resets, the same button puts it into the ROM's download mode: that is the
// chip, not this.
#define BUTTON_SHORT_MS      1000
#define BUTTON_LONG_MS       3000
#define BUTTON_VERY_LONG_MS 10000

esp_err_t button_start(void);
