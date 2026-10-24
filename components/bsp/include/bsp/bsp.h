#pragma once

// CoreS3 board bring-up. Precondition for both `audio` and `ui`, and part of
// neither. See docs/hardware.md for the chips and docs/architecture.md for
// why this is its own layer.

#include <stdbool.h>
#include "esp_err.h"

// Brings up, in order: I2C, AXP2101 rails, AW9523B expander, the onboard
// ES7210 taken OFF the shared I2S bus, the module's ES8388, LCD, touch.
esp_err_t bsp_init(void);

// Onboard AW88298 speaker. Alert tones only - an open-air speaker beside the
// mic brings AEC back, which this design exists to avoid.
esp_err_t bsp_speaker_set_muted(bool muted);
