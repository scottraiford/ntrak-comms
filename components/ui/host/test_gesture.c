#include "check.h"
#include "gesture.h"
#include <string.h>

static gesture_state_t g;
static gesture_out_t out;
static int presses;        // frames where LVGL would see pressed

static gesture_t feed(int n, int x0, int y0, int x1, int y1, uint32_t t)
{
    touch_point_t p[2] = { { x0, y0 }, { x1, y1 } };
    gesture_t r = gesture_feed(&g, p, n, t, &out);
    if (out.pressed) presses++;
    return r;
}

int main(void)
{
    // A quick single tap, shorter than the hold, is replayed: exactly one pressed frame at its point.
    gesture_init(&g); presses = 0;
    CHECK(feed(1, 50, 60, 0, 0, 0) == GESTURE_NONE); CHECK(!out.pressed);
    CHECK(feed(1, 50, 60, 0, 0, 30) == GESTURE_NONE); CHECK(!out.pressed);
    CHECK(feed(0, 0, 0, 0, 0, 60) == GESTURE_NONE); CHECK(out.pressed && out.x == 50 && out.y == 60);
    CHECK(feed(0, 0, 0, 0, 0, 90) == GESTURE_NONE); CHECK(!out.pressed);
    CHECK(presses == 1);

    // A long single press passes through after the hold and stays pressed until lift.
    gesture_init(&g); presses = 0;
    feed(1, 10, 10, 0, 0, 0); feed(1, 12, 10, 0, 0, 40); CHECK(presses == 0);
    feed(1, 14, 10, 0, 0, 90); CHECK(out.pressed && out.x == 14);
    feed(1, 16, 10, 0, 0, 200); CHECK(out.pressed);
    feed(0, 0, 0, 0, 0, 260); CHECK(!out.pressed);
    CHECK(presses == 2);

    // A drag's release reports where the finger was last, not (0,0): a slider takes the
    // release point as its value, and (0,0) would drop it to its minimum.
    gesture_init(&g); presses = 0;
    feed(1, 60, 167, 0, 0, 0); feed(1, 60, 167, 0, 0, 90);
    feed(1, 130, 168, 0, 0, 120); feed(1, 200, 167, 0, 0, 150);
    feed(0, 0, 0, 0, 0, 180); CHECK(!out.pressed && out.x == 200 && out.y == 167);
    CHECK(feed(0, 0, 0, 0, 0, 210) == GESTURE_NONE && out.x == 200);   // and stays there while up

    // Two-finger swipe right: detected on lift, LVGL never sees a press.
    gesture_init(&g); presses = 0;
    CHECK(feed(2, 100, 100, 100, 140, 0) == GESTURE_NONE);
    CHECK(feed(2, 140, 100, 140, 140, 100) == GESTURE_NONE);
    CHECK(feed(2, 190, 100, 190, 140, 200) == GESTURE_NONE);
    CHECK(feed(0, 0, 0, 0, 0, 260) == GESTURE_SWIPE_RIGHT);
    CHECK(presses == 0);

    // Fingers land one at a time: the first contact is withheld, so no spurious tap, and the swipe still counts.
    gesture_init(&g); presses = 0;
    feed(1, 100, 100, 0, 0, 0);
    feed(1, 101, 100, 0, 0, 40);
    feed(2, 102, 100, 102, 140, 60);
    feed(2, 160, 100, 160, 140, 200);
    feed(2, 180, 100, 180, 140, 300);
    CHECK(feed(1, 180, 140, 0, 0, 340) == GESTURE_SWIPE_RIGHT);   // one finger lifted first
    feed(1, 180, 140, 0, 0, 400); CHECK(!out.pressed);             // lingering finger stays suppressed
    feed(0, 0, 0, 0, 0, 450);
    feed(1, 20, 20, 0, 0, 500); feed(1, 20, 20, 0, 0, 600); CHECK(out.pressed);   // and touch works again afterwards
    CHECK(presses == 1);

    // Pinch is not a swipe.
    gesture_init(&g);
    feed(2, 100, 100, 200, 100, 0);
    feed(2, 140, 100, 160, 100, 150);
    CHECK(feed(0, 0, 0, 0, 0, 300) == GESTURE_NONE);

    // Diagonal, too short, too slow: none.
    gesture_init(&g);
    feed(2, 100, 100, 100, 140, 0); feed(2, 170, 170, 170, 210, 200);
    CHECK(feed(0, 0, 0, 0, 0, 300) == GESTURE_NONE);
    gesture_init(&g);
    feed(2, 100, 100, 100, 140, 0); feed(2, 130, 100, 130, 140, 200);
    CHECK(feed(0, 0, 0, 0, 0, 300) == GESTURE_NONE);
    gesture_init(&g);
    feed(2, 100, 100, 100, 140, 0); feed(2, 200, 100, 200, 140, 900);
    CHECK(feed(0, 0, 0, 0, 0, 1000) == GESTURE_NONE);

    // Vertical swipe up.
    gesture_init(&g);
    feed(2, 100, 200, 140, 200, 0); feed(2, 100, 120, 140, 120, 200);
    CHECK(feed(0, 0, 0, 0, 0, 300) == GESTURE_SWIPE_UP);

    // One finger on the PTT screen: press, volume drag, or nothing.
    CHECK(gesture_classify_press(0, 0, 50) == PRESS_PENDING);       // undecided: nothing sent yet
    CHECK(gesture_classify_press(0, 0, 120) == PRESS_BUTTON);       // held still: a press
    CHECK(gesture_classify_press(6, -8, 130) == PRESS_BUTTON);      // a fingertip's jitter is still a press
    CHECK(gesture_classify_press(0, -30, 40) == PRESS_VOLUME);      // up
    CHECK(gesture_classify_press(3, 24, 40) == PRESS_VOLUME);       // down, at the threshold
    CHECK(gesture_classify_press(30, 5, 40) == PRESS_IGNORE);       // sideways: no press, no volume
    CHECK(gesture_classify_press(30, 40, 40) == PRESS_VOLUME);      // mostly vertical wins
    CHECK(gesture_classify_press(40, -30, 40) == PRESS_IGNORE);     // mostly sideways
    CHECK(gesture_volume_from_drag(75, -50) == 100);                // up 50 px: +25, clamped
    CHECK(gesture_volume_from_drag(75, 20) == 65);                  // down 20 px: -10
    CHECK(gesture_volume_from_drag(75, 400) == 0);                  // far down: muted, not negative
    CHECK(gesture_volume_from_drag(0, -VOLUME_TRAVEL_PX) == 100);   // the full travel spans the range
    DONE();
}
