#pragma once

// Seeed XIAO ESP32-C6. The RF path runs through an antenna switch the
// firmware must drive: GPIO3 low powers the switch, GPIO14 selects the antenna
// (low: the ceramic one on the board; high: the U.FL connector). Source: the
// board's initVariant() in espressif/arduino-esp32, variants/XIAO_ESP32C6.
// UNVERIFIED on the bench until WiFi connects with these levels.

#define BOARD_RF_SWITCH_EN_GPIO    3
#define BOARD_RF_ANT_SELECT_GPIO  14
#define BOARD_RF_ANT_EXTERNAL      0   // 1: use the U.FL connector

void board_init(void);
