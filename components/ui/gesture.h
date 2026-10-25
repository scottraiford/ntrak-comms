#pragma once
// Two-finger swipe detection and the single-point filter that keeps the
// landing and lifting of a second finger from registering as taps. Pure
// logic; host-tested in host/test_gesture.c. See docs/ui.md §7.

#include <stdbool.h>
#include <stdint.h>
#include "contracts/touch.h"

typedef enum { GESTURE_NONE = 0, GESTURE_SWIPE_LEFT, GESTURE_SWIPE_RIGHT,
               GESTURE_SWIPE_UP, GESTURE_SWIPE_DOWN } gesture_t;

typedef struct {
    int      phase;                  // internal
    uint32_t t0;
    int16_t  px, py;                 // pending single contact
    int      x0, y0, x1, y1;         // two-finger centroid, start and latest
    int      spread0, spread1;
} gesture_state_t;

typedef struct { bool pressed; int16_t x, y; } gesture_out_t;

void      gesture_init(gesture_state_t *g);
// Feed the contacts seen this read period. `out` is what LVGL's pointer
// device should report. Returns a swipe when one completes.
gesture_t gesture_feed(gesture_state_t *g, const touch_point_t *pts, int n,
                       uint32_t now_ms, gesture_out_t *out);
