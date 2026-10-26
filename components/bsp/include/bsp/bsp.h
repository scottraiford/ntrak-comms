#pragma once

// CoreS3 board bring-up. Precondition for both `audio` and `ui`, and part of
// neither. See docs/hardware.md for the chips and docs/architecture.md for
// why this is its own layer.

#include <stdbool.h>
#include "esp_err.h"
#include "contracts/touch.h"

// Brings up, in order: I2C, AXP2101 rails, AW9523B expander, the onboard
// ES7210 taken OFF the shared I2S bus, the module's ES8388, LCD, touch.
esp_err_t bsp_init(void);

// The ILI9342 panel, for the UI's LVGL flush. Both are esp_lcd handles.
typedef struct {
    void *panel;      // esp_lcd_panel_handle_t
    void *io;         // esp_lcd_panel_io_handle_t
} bsp_display_t;
esp_err_t bsp_display_init(bsp_display_t *out);

// FT6336U contacts, up to `max`; polled, not interrupt-driven (docs/hardware.md).
esp_err_t bsp_touch_read(touch_point_t *pts, int max, int *count);

// Full-duplex I2S to the Module Audio's ES8388, stereo 16-bit slots at
// `sample_rate`, with the onboard ES7210 taken off the bus first. Both are
// i2s_chan_handle_t.
typedef struct {
    void *tx;
    void *rx;
} bsp_audio_t;
esp_err_t bsp_audio_init(bsp_audio_t *out, int sample_rate);

// The Module Audio's STM32 reports TRRS insertion over I2C; polled.
bool bsp_headset_present(void);
// The Module Audio's three LEDs, all one colour: 0xRRGGBB, 0 = off.
esp_err_t bsp_module_leds(uint32_t rgb);
esp_err_t bsp_module_led_brightness(uint8_t percent);   // 0..100


// Onboard AW88298 speaker. Alert tones only - an open-air speaker beside the
// mic brings AEC back, which this design exists to avoid.
esp_err_t bsp_speaker_set_muted(bool muted);
