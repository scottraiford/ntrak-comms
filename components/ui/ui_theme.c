#include "ui_theme.h"
#include "contracts/station_schema.h"
#include <string.h>

const lv_font_t *ui_font_small  = &lv_font_montserrat_14;
const lv_font_t *ui_font_body   = &lv_font_montserrat_16;
const lv_font_t *ui_font_button = &lv_font_montserrat_20;

// docs/ui.md §7: eight colours distinct at ~100 px, none of them the chrome colour.

lv_color_t ui_palette(uint8_t idx) { return lv_color_hex(station_palette[idx % STATION_PALETTE_N]); }

lv_color_t ui_text_on(lv_color_t bg)
{
    return lv_color_brightness(bg) > 150 ? lv_color_black() : lv_color_white();
}

void ui_theme_screen(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(UI_COLOR_DARK), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_style_radius(scr, 0, 0);
    lv_obj_set_scrollable(scr, false);
}

lv_obj_t *ui_plain(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
    lv_obj_set_scrollable(o, false);
    return o;
}

lv_obj_t *ui_label(lv_obj_t *parent, const char *text, const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    return l;
}

// Pressed, the colours swap and a border in the old background keeps the shape: the theme's
// own pressed state (35% darker) does not show on the device's panel.
lv_obj_t *ui_button(lv_obj_t *parent, const char *text, lv_color_t bg, lv_color_t fg)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_set_style_bg_color(b, fg, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(b, fg, 0);
    lv_obj_set_style_text_color(b, bg, LV_STATE_PRESSED);
    lv_obj_set_style_border_color(b, bg, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_border_width(b, 2, LV_STATE_PRESSED);
    lv_obj_set_style_recolor_opa(b, LV_OPA_TRANSP, LV_STATE_PRESSED);
    lv_obj_set_style_radius(b, 6, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 6, 0);
    lv_obj_t *l = ui_label(b, text, ui_font_body, fg);
    lv_obj_remove_local_style_prop(l, LV_STYLE_TEXT_COLOR, 0);   // inherits the button's, pressed or not
    lv_obj_center(l);
    return b;
}

void ui_row_pressed_style(lv_obj_t *b)
{
    lv_obj_set_style_bg_color(b, lv_color_hex(UI_COLOR_ROW_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_recolor_opa(b, LV_OPA_TRANSP, LV_STATE_PRESSED);
    lv_obj_set_style_border_side(b, LV_BORDER_SIDE_LEFT, LV_STATE_PRESSED);
    lv_obj_set_style_border_color(b, lv_color_hex(UI_COLOR_LIGHT), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(b, 5, LV_STATE_PRESSED);
}

// One UTF-8 sequence -> code point; advances *p past it.
static uint32_t utf8_next(const char **p)
{
    const unsigned char *s = (const unsigned char *)*p;
    uint32_t cp; int n;
    if (s[0] < 0x80)              { cp = s[0];        n = 1; }
    else if ((s[0] & 0xE0) == 0xC0) { cp = s[0] & 0x1F; n = 2; }
    else if ((s[0] & 0xF0) == 0xE0) { cp = s[0] & 0x0F; n = 3; }
    else                          { cp = s[0] & 0x07; n = 4; }
    for (int i = 1; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) { n = i; break; }           // truncated sequence: stop at it
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    *p += n;
    return cp;
}

// Wraps by character - code point, not byte - so a multi-byte sequence is
// measured once and never split by a break.
void ui_charwrap(char *dst, size_t cap, const char *src, const lv_font_t *font, int32_t max_w)
{
    size_t o = 0;
    int32_t w = 0;
    const char *p = src;
    while (*p && o + 5 < cap) {
        const char *start = p;
        uint32_t cp = utf8_next(&p);
        const char *peek = p;
        uint32_t next = *peek ? utf8_next(&peek) : 0;
        int32_t cw = lv_font_get_glyph_width(font, cp, next);
        if (w + cw > max_w && w > 0) { dst[o++] = '\n'; w = 0; }
        size_t len = (size_t)(p - start);
        memcpy(dst + o, start, len);
        o += len;
        w += cw;
    }
    dst[o] = 0;
}
