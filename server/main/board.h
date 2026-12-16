#pragma once

#include <stdbool.h>
#include "sdkconfig.h"
#include "server_config/server_config.h"

// The boards the server runs on, one per chip: the build's target picks the
// board (docs/server.md, "Boards"). Each says what it has; the glue starts only
// those parts, and the page shows only the settings for them (BOARD_CAPS).

#if CONFIG_IDF_TARGET_ESP32C6

// Seeed XIAO ESP32-C6: WiFi, a status light and a button.
#define BOARD_NAME       "Seeed XIAO ESP32-C6"
#define BOARD_WIFI       1
#define BOARD_ETHERNET   0
#define BOARD_TAILSCALE  0
#define BOARD_LED        1
#define BOARD_BUTTON     1
#define BOARD_SPEAKER    0
#define BOARD_CAPS       (SCF_CAP_WIFI | SCF_CAP_LED)
#define BOARD_LOG_LINES  64              // the page's log, in internal RAM (~14 KB)

// The RF path runs through an antenna switch the firmware must drive: GPIO3 low
// powers the switch, GPIO14 selects the antenna (low: the ceramic one on the
// board; high: the U.FL connector). Source: the board's initVariant() in
// espressif/arduino-esp32, variants/XIAO_ESP32C6. Verified on the bench
// (2026-11-25): WiFi joins with these levels.
#define BOARD_RF_SWITCH_EN_GPIO    3
#define BOARD_RF_ANT_SELECT_GPIO  14
#define BOARD_RF_ANT_EXTERNAL      0   // 1: use the U.FL connector

// The user LED (yellow, beside USB-C), on PWM. GPIO15 per Seeed's board file;
// active low, verified on the bench (2026-11-25: it breathes dark-to-dim; were it
// inverted it would sit lit with brief dips).
#define BOARD_LED_GPIO            15
#define BOARD_LED_ACTIVE_LOW       1

// The BOOT button: GPIO9, the C6's boot-mode strapping pin, low while pressed.
// Read only once the firmware runs. Seeed's board file does not name it; verified
// on the bench (2026-11-26: a short press blinked the address).
#define BOARD_BUTTON_GPIO          9

#elif CONFIG_IDF_TARGET_ESP32P4

// Waveshare ESP32-P4-ETH: wired Ethernet, a Tailscale client, no radio. Its BOOT
// button shares GPIO35 with the Ethernet transmit line TXD1, so it cannot be read
// while the server runs, and its only LED is the power light: firmware upload
// opens only after a power-on or RESET (web_ota_open_at_boot).
#define BOARD_NAME       "Waveshare ESP32-P4-ETH"
#define BOARD_WIFI       0
#define BOARD_ETHERNET   1
#define BOARD_TAILSCALE  1
#define BOARD_LED        0
#define BOARD_BUTTON     0
#define BOARD_SPEAKER    1
#define BOARD_CAPS       SCF_CAP_TAILSCALE
#define BOARD_LOG_LINES  1024            // the page's log, in PSRAM (~230 KB)

// An IP101GRI on the P4's internal EMAC, RMII, wired to ESP-IDF's P4 defaults:
// MDC 31, MDIO 52, TX_EN 49, TXD0 34, TXD1 35, CRS_DV 28, RXD0 29, RXD1 30, and the
// PHY's 50 MHz clock into GPIO50. Its address straps to 1. From the board's
// schematic; verified on the bench (2026-12-15: PHY ID 0243:0c54, 100 Mbit/s full).
#define BOARD_ETH_PHY_RESET_GPIO  51

// The speaker (speaker.c): an ES8311 codec (U9) on I2C at 0x18 (its CE pin is
// tied low) and I2S, into an NS4150B amplifier (U11) on the SPK connector (H6,
// MX1.25 2-pin), enabled by PA_CTRL (pulled low by R69, so off until driven).
// The codec's ADC output (GPIO11) and the board's microphone are not used.
// From the board's schematic; not yet heard on the bench.
#define BOARD_CODEC_SDA_GPIO       7
#define BOARD_CODEC_SCL_GPIO       8
#define BOARD_CODEC_MCLK_GPIO     13
#define BOARD_CODEC_BCLK_GPIO     12
#define BOARD_CODEC_LRCK_GPIO     10
#define BOARD_CODEC_DIN_GPIO       9      // DSDIN: the P4's I2S output, the codec's DAC input
#define BOARD_AMP_ENABLE_GPIO     53      // PA_CTRL, high: on

#else
#error "no board for this target: the server builds for esp32c6 (XIAO) and esp32p4 (P4-ETH)"
#endif

void board_init(void);
#if BOARD_LED
void board_led(float level);          // 0 off .. 1 full; gamma is the caller's
#endif
#if BOARD_BUTTON
bool board_button_pressed(void);
#endif
#if BOARD_WIFI
void board_antenna(bool external);    // the RF switch: false the ceramic antenna, true the U.FL connector
#endif
