// Splash: the logo in grayscale, coloured in from the bottom over 5 s, with
// a status line beneath. Also the screen for every not-READY state after
// boot (docs/ui.md §2-3).

#include "ui_internal.h"
#include "ui_theme.h"
#include "splash_logo.h"
#include <stdlib.h>
#include <string.h>

#define WIPE_MS   5000
#define STATUS_H  28

static lv_obj_t *scr, *status, *clip, *img_color, *img_gray;
static lv_image_dsc_t dsc_color, dsc_gray;
static uint8_t *gray;
static int top;
static uint32_t wipe_start;
static bool wiping;

static void on_press(lv_event_t *e) { (void)e; ui_open_config(); }

static void make_gray(const uint8_t *src)
{
    gray = malloc(SPLASH_LOGO_BYTES);              // >4 KB: PSRAM on the device
    if (!gray) return;
    for (size_t i = 0; i < SPLASH_LOGO_BYTES; i += 2) {
        uint16_t v = (uint16_t)(src[i] | (src[i + 1] << 8));
        uint32_t r = ((v >> 11) & 31) << 3, g = ((v >> 5) & 63) << 2, b = (v & 31) << 3;
        uint32_t y = (r * 299 + g * 587 + b * 114) / 1000;
        uint16_t gv = (uint16_t)(((y >> 3) << 11) | ((y >> 2) << 5) | (y >> 3));
        gray[i] = (uint8_t)gv; gray[i + 1] = (uint8_t)(gv >> 8);
    }
}

static void set_dsc(lv_image_dsc_t *d, const uint8_t *px)
{
    memset(d, 0, sizeof *d);
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = LV_COLOR_FORMAT_RGB565;
    d->header.w = SPLASH_LOGO_W;
    d->header.h = SPLASH_LOGO_H;
    d->header.stride = SPLASH_LOGO_W * 2;
    d->data_size = SPLASH_LOGO_BYTES;
    d->data = px;
}

static void set_reveal(int h)
{
    lv_obj_set_size(clip, SPLASH_LOGO_W, h);
    lv_obj_set_y(clip, top + SPLASH_LOGO_H - h);
}

void ui_splash_build(const uint8_t *logo)
{
    scr = lv_obj_create(NULL);
    ui_theme_screen(scr);
    lv_obj_set_clickable(scr, true);
    lv_obj_add_event_cb(scr, on_press, LV_EVENT_PRESSED, NULL);

    make_gray(logo);
    set_dsc(&dsc_color, logo);
    set_dsc(&dsc_gray, gray ? gray : logo);
    top = (UI_H - STATUS_H - SPLASH_LOGO_H) / 2;
    int left = (UI_W - SPLASH_LOGO_W) / 2;

    // Nothing on the splash may take a press for itself: the screen's handler is
    // the "any touch opens configuration" rule, and LVGL does not bubble a press
    // from a clickable child to its parent.
    img_gray = lv_image_create(scr);
    lv_image_set_src(img_gray, &dsc_gray);
    lv_obj_set_pos(img_gray, left, top);
    lv_obj_set_clickable(img_gray, false);

    clip = ui_plain(scr);                          // children are clipped to it
    lv_obj_set_x(clip, left);
    lv_obj_set_clickable(clip, false);
    img_color = lv_image_create(clip);
    lv_image_set_src(img_color, &dsc_color);
    lv_obj_set_clickable(img_color, false);
    lv_obj_align(img_color, LV_ALIGN_BOTTOM_MID, 0, 0);
    set_reveal(0);

    status = ui_label(scr, "", ui_font_body, lv_color_hex(UI_COLOR_LIGHT));
    lv_obj_set_width(status, UI_W - 16);                      // a long reason scrolls rather than run off both edges
    lv_label_set_long_mode(status, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(status, LV_ALIGN_BOTTOM_MID, 0, -6);
}

lv_obj_t *ui_splash_screen(void) { return scr; }

void ui_splash_set_status(const char *text)
{
    lv_label_set_text(status, text);
    lv_obj_align(status, LV_ALIGN_BOTTOM_MID, 0, -6);
}

void ui_splash_start_wipe(uint32_t now)
{
    wipe_start = now;
    wiping = true;
    set_reveal(0);
}

void ui_splash_tick(uint32_t now)
{
    if (!wiping) return;
    uint32_t el = now - wipe_start;
    if (el >= WIPE_MS) { set_reveal(SPLASH_LOGO_H); wiping = false; return; }
    set_reveal((int)((uint64_t)SPLASH_LOGO_H * el / WIPE_MS));
}

void ui_splash_show_colored(void)
{
    wiping = false;
    set_reveal(SPLASH_LOGO_H);
}
