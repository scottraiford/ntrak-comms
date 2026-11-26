// LVGL configuration, shared by the device build and the host simulator.
// Reached through -DLV_CONF_PATH from both; anything not set here takes
// LVGL's default (lv_conf_internal.h), or the Kconfig default on the device.
#ifndef LV_CONF_H
#define LV_CONF_H

#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_RGB565   // 9.6 deprecates LV_COLOR_DEPTH
#define LV_DPI_DEF 200                     // 320x240 on 2.0" - docs/ui.md
#define LV_DEF_REFR_PERIOD 33

// LVGL's heap: a fixed pool, placed in PSRAM on the device. Widgets and styles
// are not real-time; internal RAM is for the codec and DMA (docs/protocol.md).
#define LV_USE_STDLIB_MALLOC  LV_STDLIB_BUILTIN
#define LV_USE_STDLIB_STRING  LV_STDLIB_BUILTIN
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_BUILTIN
#ifdef ESP_PLATFORM
#define LV_MEM_SIZE (48 * 1024)
#else
#define LV_MEM_SIZE (8 * 1024 * 1024)      // host: snapshots need 300 KB each; the tour reports the real peak
#endif
#ifdef ESP_PLATFORM
#define LV_MEM_POOL_INCLUDE "esp_heap_caps.h"
#define LV_MEM_POOL_ALLOC(size) heap_caps_malloc(size, MALLOC_CAP_SPIRAM)
#endif

#define LV_USE_OS LV_OS_NONE
#define LV_USE_LOG 0
#define LV_USE_ASSERT_NULL 1
#define LV_USE_ASSERT_MALLOC 1

#define LV_USE_SNAPSHOT 1                  // headless screenshots in the simulator
#define LV_USE_FLEX 1
#define LV_USE_GRID 0

#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_16 1
#define LV_FONT_MONTSERRAT_20 1
#define LV_FONT_MONTSERRAT_28 1
#define LV_FONT_DEFAULT &lv_font_montserrat_16

#define LV_USE_THEME_DEFAULT 1
#define LV_USE_THEME_SIMPLE 0
#define LV_USE_THEME_MONO 0

// Widgets: only what docs/ui.md uses.
#define LV_USE_ANIMIMG 0
#define LV_USE_ARC 0
#define LV_USE_BAR 1        // the slider is built on it
#define LV_USE_BUTTON 1
#define LV_USE_BUTTONMATRIX 1              // keyboard depends on it
#define LV_USE_CALENDAR 0
#define LV_USE_CANVAS 0
#define LV_USE_CHART 0
#define LV_USE_CHECKBOX 0
#define LV_USE_DROPDOWN 0
#define LV_USE_IMAGE 1
#define LV_USE_IMAGEBUTTON 0
#define LV_USE_KEYBOARD 1
#define LV_USE_LABEL 1
#define LV_USE_LED 0
#define LV_USE_LINE 0
#define LV_USE_LIST 0                      // deprecated in 9.6; lists are flex columns here
#define LV_USE_MENU 0
#define LV_USE_MSGBOX 0
#define LV_USE_ROLLER 0
#define LV_USE_SCALE 0
#define LV_USE_SLIDER 1     // the mic gate's numbers
#define LV_USE_SPAN 0
#define LV_USE_SPINBOX 0
#define LV_USE_SPINNER 0
#define LV_USE_SWITCH 0
#define LV_USE_TABLE 0
#define LV_USE_TABVIEW 0
#define LV_USE_TEXTAREA 1
#define LV_USE_TILEVIEW 0
#define LV_USE_WIN 0

#define LV_USE_DEMO_WIDGETS 0
#define LV_BUILD_EXAMPLES 0

#ifndef ESP_PLATFORM
// Host simulator: SDL window, software renderer.
#define LV_USE_SDL 1
#define LV_SDL_INCLUDE_PATH <SDL.h>              // sdl2-config -I points inside SDL2/
#define LV_SDL_RENDER_MODE LV_DISPLAY_RENDER_MODE_DIRECT
#define LV_SDL_BUF_COUNT 1
#define LV_SDL_ACCELERATED 0
#define LV_SDL_DIRECT_EXIT 1
#endif

#endif /* LV_CONF_H */
