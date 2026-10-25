#pragma once

// The UI, platform-independent: screens, animations, the gesture detector.
// Runs on exactly one thread (the LVGL thread). The device port
// (ui_port_esp.c) and the host simulator (host/ui_sim.c) own that thread,
// create the LVGL display, and call these. No ESP-IDF headers here.

#include <stdbool.h>
#include <stdint.h>
#include "contracts/station_msg.h"
#include "contracts/touch.h"

// Where commands go. On the device, a FreeRTOS queue to `station`.
typedef struct {
    void (*send)(void *ctx, const station_cmd_t *cmd);
    void *ctx;
} ui_sink_t;

// Builds every screen and shows the splash. `logo_rgb565` is SPLASH_LOGO_W x
// SPLASH_LOGO_H little-endian RGB565 and must stay valid for the program.
void ui_init(const ui_sink_t *sink, const uint8_t *logo_rgb565, uint32_t now_ms);

// One event plus the snapshot it was published with. The UI keeps the pointer:
// `snap` must stay valid, and change only on this thread before the next call
// (the port's own copy, in PSRAM on the device). No copy is made here.
void ui_apply(const station_evt_t *ev, const station_snapshot_t *snap);

// Once per loop iteration, before lv_timer_handler().
void ui_tick(uint32_t now_ms);

// Raw touch contacts from the panel, every read period. Drives the two-finger
// gesture detector and returns the single point LVGL should see (pressed =
// false when the gesture detector is withholding it).
void ui_touch_points(const touch_point_t *pts, int count, uint32_t now_ms,
                     bool *pressed, int16_t *x, int16_t *y);

// What a two-finger swipe does (the simulator calls this from a hotkey).
void ui_two_finger_swipe(void);

// A key from a desktop keyboard, for hosts that have one: a printable Unicode code point, or
// LV_KEY_BACKSPACE / LV_KEY_ENTER / LV_KEY_ESC. Goes to the on-screen keyboard's text field when
// one is open and does what its keys do (Enter = OK, Esc = Back). Returns false when nothing
// is open, so the host may use the key as a hotkey instead. The device never calls it.
bool ui_key(uint32_t key);

// Test and simulator hooks.
void ui_debug_close_config(void);
