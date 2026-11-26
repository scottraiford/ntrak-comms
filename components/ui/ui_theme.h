#pragma once
#include <stddef.h>
#include <stdint.h>
#include "lvgl/lvgl.h"

#define UI_W 320
#define UI_H 240
#define UI_TOPBAR_H 36
#define UI_INFO_H   112   // six body lines: a wrapped status, the clock and the memory line
#define UI_PALETTE_N 8    // == STATION_PALETTE_N; the colours are station_palette (contracts)

#define UI_COLOR_DARK   0x1F4D2E   // docs/ui.md §1
#define UI_COLOR_DARK2  0x163A22   // bars and list backgrounds
#define UI_COLOR_LIGHT  0xFAD97A
#define UI_COLOR_RED    0xD64545
#define UI_COLOR_ROW_PRESSED 0x2F6B45   // a list row under the finger

extern const lv_font_t *ui_font_small;    // 14: info lines
extern const lv_font_t *ui_font_body;     // 16: lists, status, titles
extern const lv_font_t *ui_font_button;   // 20: PTT labels

lv_color_t ui_palette(uint8_t idx);
lv_color_t ui_text_on(lv_color_t bg);      // black or white, by luminance

void      ui_theme_screen(lv_obj_t *scr);                        // dark, no padding, no scrolling
lv_obj_t *ui_plain(lv_obj_t *parent);                            // transparent, no border/pad/scroll
lv_obj_t *ui_label(lv_obj_t *parent, const char *text, const lv_font_t *font, lv_color_t color);
lv_obj_t *ui_button(lv_obj_t *parent, const char *text, lv_color_t bg, lv_color_t fg);   // inverts while pressed
void      ui_row_pressed_style(lv_obj_t *b);                     // a list row: lighter, a bar at the left, while pressed

// Wraps `src` naively by character so no line exceeds max_w in `font`.
void ui_charwrap(char *dst, size_t cap, const char *src, const lv_font_t *font, int32_t max_w);
