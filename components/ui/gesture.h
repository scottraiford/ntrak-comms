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
    int16_t  lx, ly;                 // the last point LVGL was given while pressed
    int      x0, y0, x1, y1;         // two-finger centroid, start and latest
    int      spread0, spread1;
} gesture_state_t;

typedef struct { bool pressed; int16_t x, y; } gesture_out_t;

void      gesture_init(gesture_state_t *g);
// Feed the contacts seen this read period. `out` is what LVGL's pointer
// device should report. Returns a swipe when one completes.
gesture_t gesture_feed(gesture_state_t *g, const touch_point_t *pts, int n,
                       uint32_t now_ms, gesture_out_t *out);

// One finger on the PTT screen: a press, a volume drag, or nothing. Nothing is
// sent until the finger has either stayed put for PRESS_DECIDE_MS (a press),
// moved PRESS_MOVE_PX mostly vertically (volume) or mostly sideways (ignored),
// or lifted (a tap, sent as a press and a release). A volume swipe that starts
// on a button therefore never joins its channel or opens the mic.
typedef enum { PRESS_PENDING = 0, PRESS_BUTTON, PRESS_VOLUME, PRESS_IGNORE } press_kind_t;
#define PRESS_DECIDE_MS   120
#define PRESS_MOVE_PX      24
#define VOLUME_TRAVEL_PX  200      // a drag this long spans the whole 0..100 range

press_kind_t gesture_classify_press(int dx, int dy, uint32_t elapsed_ms);
// The volume for a drag dy pixels down (negative = up = louder) from v0, clamped.
int          gesture_volume_from_drag(int v0, int dy);
