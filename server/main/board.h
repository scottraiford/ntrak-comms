#pragma once

#include <stdbool.h>

// Seeed XIAO ESP32-C6. The RF path runs through an antenna switch the
// firmware must drive: GPIO3 low powers the switch, GPIO14 selects the antenna
// (low: the ceramic one on the board; high: the U.FL connector). Source: the
// board's initVariant() in espressif/arduino-esp32, variants/XIAO_ESP32C6.
// UNVERIFIED on the bench until WiFi connects with these levels.

#define BOARD_RF_SWITCH_EN_GPIO    3
#define BOARD_RF_ANT_SELECT_GPIO  14
#define BOARD_RF_ANT_EXTERNAL      0   // 1: use the U.FL connector

// The user LED (yellow, beside USB-C), on PWM. GPIO15 per Seeed's board file;
// its polarity is UNVERIFIED: if the LED is mostly lit with brief dips instead
// of mostly dark with gentle swells, flip BOARD_LED_ACTIVE_LOW.
#define BOARD_LED_GPIO            15
#define BOARD_LED_ACTIVE_LOW       1

// The BOOT button: GPIO9, the C6's boot-mode strapping pin, low while pressed.
// Read only once the firmware runs. UNVERIFIED on the bench: Seeed's board file
// does not name it; GPIO9 is where the C6's boot strap is.
#define BOARD_BUTTON_GPIO          9

void board_init(void);
void board_led(float level);          // 0 off .. 1 full; gamma is the caller's
bool board_button_pressed(void);
