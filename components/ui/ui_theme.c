#include "ui_theme.h"
#include <string.h>

const lv_font_t *ui_font_small  = &lv_font_montserrat_14;
const lv_font_t *ui_font_body   = &lv_font_montserrat_16;
const lv_font_t *ui_font_button = &lv_font_montserrat_20;

// docs/ui.md §7: eight colours distinct at ~100 px, none of them the chrome colour.
static const uint32_t palette[UI_PALETTE_N] = {
    0xD64545, 0xE8842C, 0x3FA34D, 0x2AA198, 0x3B82C4, 0x8E5BB5, 0xD86FA1, 0x8A8F98,
};

lv_color_t ui_palette(uint8_t idx) { return lv_color_hex(palette[idx % UI_PALETTE_N]); }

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

lv_obj_t *ui_button(lv_obj_t *parent, const char *text, lv_color_t bg, lv_color_t fg)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(b, 6, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 6, 0);
    lv_obj_t *l = ui_label(b, text, ui_font_body, fg);
    lv_obj_center(l);
    return b;
}

void ui_charwrap(char *dst, size_t cap, const char *src, const lv_font_t *font, int32_t max_w)
{
    size_t o = 0;
    int32_t w = 0;
    for (const char *p = src; *p && o + 2 < cap; p++) {
        int32_t cw = lv_font_get_glyph_width(font, (uint8_t)*p, (uint8_t)p[1]);
        if (w + cw > max_w && w > 0) { dst[o++] = '\n'; w = 0; }
        dst[o++] = *p;
        w += cw;
    }
    dst[o] = 0;
}
