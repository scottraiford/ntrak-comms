#pragma once
// A touch contact, in screen pixels. Produced by `bsp` (FT6336U) or the host
// simulator, consumed by `ui`'s gesture detector.
#include <stdint.h>
typedef struct { int16_t x, y; } touch_point_t;
#define TOUCH_MAX_POINTS 2
