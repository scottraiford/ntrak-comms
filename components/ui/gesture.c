#include "gesture.h"
#include <stdlib.h>

#define HOLD_MS         80     // a single contact is withheld this long in case a second lands
#define MIN_TRAVEL      60     // px, ~7.6 mm at 200 PPI
#define MAX_SPREAD_DELTA 30    // px; more than this is a pinch, not a swipe
#define MIN_DURATION    80
#define MAX_DURATION    700

enum { IDLE, PENDING, REPLAY, PASS, TWO, SETTLE };

void gesture_init(gesture_state_t *g) { *g = (gesture_state_t){ 0 }; }

static int dist(const touch_point_t *a, const touch_point_t *b)
{
    int dx = a->x - b->x, dy = a->y - b->y;
    // integer sqrt is overkill; compare squared distances via a cheap norm
    dx = abs(dx); dy = abs(dy);
    return dx > dy ? dx + dy / 2 : dy + dx / 2;
}

static gesture_t evaluate(const gesture_state_t *g, uint32_t now)
{
    int dx = g->x1 - g->x0, dy = g->y1 - g->y0;
    uint32_t dt = now - g->t0;
    if (dt < MIN_DURATION || dt > MAX_DURATION) return GESTURE_NONE;
    if (abs(g->spread1 - g->spread0) > MAX_SPREAD_DELTA) return GESTURE_NONE;
    if (abs(dx) >= MIN_TRAVEL && abs(dx) > abs(dy) * 2) return dx > 0 ? GESTURE_SWIPE_RIGHT : GESTURE_SWIPE_LEFT;
    if (abs(dy) >= MIN_TRAVEL && abs(dy) > abs(dx) * 2) return dy > 0 ? GESTURE_SWIPE_DOWN : GESTURE_SWIPE_UP;
    return GESTURE_NONE;
}

gesture_t gesture_feed(gesture_state_t *g, const touch_point_t *pts, int n,
                       uint32_t now, gesture_out_t *out)
{
    gesture_t result = GESTURE_NONE;
    out->pressed = false;
    // Released, the pointer stays where it was: LVGL reads the point of a release (a slider
    // takes it as its final value), so a release at (0,0) would drag it to its minimum.
    out->x = g->lx; out->y = g->ly;

    if (n >= 2) {
        int cx = (pts[0].x + pts[1].x) / 2, cy = (pts[0].y + pts[1].y) / 2;
        int sp = dist(&pts[0], &pts[1]);
        if (g->phase != TWO) {
            g->phase = TWO;
            g->x0 = cx; g->y0 = cy; g->spread0 = sp; g->t0 = now;
        }
        g->x1 = cx; g->y1 = cy; g->spread1 = sp;
        return GESTURE_NONE;                      // LVGL sees nothing while two fingers are down
    }

    switch (g->phase) {
    case IDLE:
        if (n == 1) { g->phase = PENDING; g->t0 = now; g->px = pts[0].x; g->py = pts[0].y; }
        break;
    case PENDING:
        if (n == 0) {                             // a tap shorter than the hold: replay it
            g->phase = REPLAY;
            out->pressed = true; out->x = g->px; out->y = g->py;
        } else if (now - g->t0 >= HOLD_MS) {
            g->phase = PASS;
            out->pressed = true; out->x = pts[0].x; out->y = pts[0].y;
        } else {
            g->px = pts[0].x; g->py = pts[0].y;   // still withheld
        }
        break;
    case REPLAY:                                  // the release half of the replayed tap
        g->phase = n == 1 ? PENDING : IDLE;
        if (n == 1) { g->t0 = now; g->px = pts[0].x; g->py = pts[0].y; }
        break;
    case PASS:
        if (n == 1) { out->pressed = true; out->x = pts[0].x; out->y = pts[0].y; }
        else g->phase = IDLE;
        break;
    case TWO:                                     // a finger lifted
        result = evaluate(g, now);
        g->phase = n == 0 ? IDLE : SETTLE;
        break;
    case SETTLE:                                  // wait for every finger to lift
        if (n == 0) g->phase = IDLE;
        break;
    }
    if (out->pressed) { g->lx = out->x; g->ly = out->y; }
    return result;
}

press_kind_t gesture_classify_press(int dx, int dy, uint32_t elapsed_ms)
{
    int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    if (ay >= PRESS_MOVE_PX && ay >= ax) return PRESS_VOLUME;
    if (ax >= PRESS_MOVE_PX) return PRESS_IGNORE;
    return elapsed_ms >= PRESS_DECIDE_MS ? PRESS_BUTTON : PRESS_PENDING;
}

int gesture_volume_from_drag(int v0, int dy)
{
    int v = v0 - dy * 100 / VOLUME_TRAVEL_PX;
    return v < 0 ? 0 : v > 100 ? 100 : v;
}
