// PTT screen: four buttons in a 2x2 flex grid. The joined button grows to
// about 2x area (flex_grow 241 against 100, docs/ui.md §7) and transmits
// while held. Join and transmit are the station's decisions; this file
// animates and reports.

#include "ui_internal.h"
#include "ui_theme.h"
#include <stdint.h>
#include <string.h>

#define GROW_BASE   100
#define GROW_JOINED 241
#define GROW_MS     400

static lv_obj_t *scr, *rows[2], *btns[STATION_BUTTONS], *labels[STATION_BUTTONS];
static int joined = -1;          // what the station says we are in
static int joining = -1;         // a join the server has not confirmed yet
static int grown = -1;           // the button the layout currently targets (animating or settled)
static bool transmitting;
static lv_timer_t *denied_timer;

static int row_of(int idx) { return idx / 2; }

static void rewrap(int idx)
{
    const station_snapshot_t *s = ui_snapshot();
    char buf[64];
    int32_t w = lv_obj_get_content_width(btns[idx]);
    if (w <= 0) w = 140;
    ui_charwrap(buf, sizeof buf, s->config.buttons[idx].label, ui_font_button, w);
    lv_label_set_text(labels[idx], buf);
    lv_obj_center(labels[idx]);
}

static void on_size(lv_event_t *e)
{
    rewrap((int)(intptr_t)lv_event_get_user_data(e));
}

static void on_button(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    lv_event_code_t code = lv_event_get_code(e);
    station_cmd_t c = { .index = (uint8_t)idx };
    if (code == LV_EVENT_PRESSED) c.kind = STATION_CMD_BUTTON_DOWN;
    else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) c.kind = STATION_CMD_BUTTON_UP;
    else return;
    ui_send(&c);
}

static void grow_exec(void *var, int32_t v) { lv_obj_set_flex_grow(var, (uint8_t)v); }

static void grow_done(lv_anim_t *a)
{
    station_cmd_t c = { .kind = STATION_CMD_GROW_DONE, .index = (uint8_t)(intptr_t)lv_anim_get_user_data(a) };
    ui_send(&c);
}

static void animate_grow(lv_obj_t *o, int to, int notify_idx)
{
    int from = lv_obj_get_style_flex_grow(o, 0);
    lv_anim_delete(o, grow_exec);
    if (from == to) { if (notify_idx >= 0) { lv_anim_t tmp; lv_anim_init(&tmp); lv_anim_set_user_data(&tmp, (void *)(intptr_t)notify_idx); grow_done(&tmp); } return; }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, o);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_exec_cb(&a, grow_exec);
    lv_anim_set_duration(&a, GROW_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    if (notify_idx >= 0) {
        lv_anim_set_completed_cb(&a, grow_done);
        lv_anim_set_user_data(&a, (void *)(intptr_t)notify_idx);
    }
    lv_anim_start(&a);
}

static void layout_for(int idx, bool animate)
{
    grown = idx;
    for (int i = 0; i < STATION_BUTTONS; i++) {
        int g = i == idx ? GROW_JOINED : GROW_BASE;
        if (animate) animate_grow(btns[i], g, i == idx ? i : -1);
        else lv_obj_set_flex_grow(btns[i], (uint8_t)g);
    }
    for (int r = 0; r < 2; r++) {
        int g = (idx >= 0 && row_of(idx) == r) ? GROW_JOINED : GROW_BASE;
        if (animate) animate_grow(rows[r], g, -1);
        else lv_obj_set_flex_grow(rows[r], (uint8_t)g);
    }
}

static void set_border(int idx, lv_color_t color, int width)
{
    lv_obj_set_style_border_color(btns[idx], color, 0);
    lv_obj_set_style_border_width(btns[idx], width, 0);
}

static void refresh_borders(void)
{
    for (int i = 0; i < STATION_BUTTONS; i++)
        set_border(i, lv_color_hex(UI_COLOR_LIGHT), (i == joined && transmitting) ? 5 : 0);
}

void ui_ptt_build(void)
{
    scr = lv_obj_create(NULL);
    ui_theme_screen(scr);
    lv_obj_t *col = ui_plain(scr);
    lv_obj_set_size(col, UI_W, UI_H);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(col, 4, 0);
    lv_obj_set_style_pad_row(col, 4, 0);

    for (int r = 0; r < 2; r++) {
        rows[r] = ui_plain(col);
        lv_obj_set_width(rows[r], LV_PCT(100));
        lv_obj_set_flex_flow(rows[r], LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(rows[r], 4, 0);
        lv_obj_set_flex_grow(rows[r], GROW_BASE);
        for (int c = 0; c < 2; c++) {
            int idx = r * 2 + c;
            btns[idx] = lv_button_create(rows[r]);
            lv_obj_set_height(btns[idx], LV_PCT(100));
            lv_obj_set_flex_grow(btns[idx], GROW_BASE);
            lv_obj_set_style_radius(btns[idx], 10, 0);
            lv_obj_set_style_shadow_width(btns[idx], 0, 0);
            lv_obj_set_style_pad_all(btns[idx], 6, 0);
            lv_obj_set_style_bg_opa(btns[idx], LV_OPA_COVER, 0);
            lv_obj_add_event_cb(btns[idx], on_button, LV_EVENT_ALL, (void *)(intptr_t)idx);
            lv_obj_add_event_cb(btns[idx], on_size, LV_EVENT_SIZE_CHANGED, (void *)(intptr_t)idx);
            labels[idx] = ui_label(btns[idx], "", ui_font_button, lv_color_white());
            lv_obj_set_style_text_align(labels[idx], LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_center(labels[idx]);
        }
    }
}

lv_obj_t *ui_ptt_screen(void) { return scr; }

void ui_ptt_update(void)
{
    const station_snapshot_t *s = ui_snapshot();
    joined = s->joined;
    transmitting = s->transmitting;
    for (int i = 0; i < STATION_BUTTONS; i++) {
        lv_color_t bg = ui_palette(s->config.buttons[i].color);
        lv_obj_set_style_bg_color(btns[i], bg, 0);
        lv_obj_set_style_text_color(labels[i], ui_text_on(bg), 0);
        lv_obj_set_style_opa(btns[i], s->button_available[i] ? LV_OPA_COVER : LV_OPA_40, 0);
        rewrap(i);
    }
    // A refresh must not fight a join in progress: the layout follows the
    // join until the server answers, and is only touched if it is wrong.
    int target = joining >= 0 ? joining : joined;
    if (target != grown) layout_for(target, false);
    refresh_borders();
}

void ui_ptt_joining(int idx)
{
    joining = idx;
    transmitting = false;
    refresh_borders();
    layout_for(idx, true);                        // the old button shrinks as this one grows
}

void ui_ptt_joined(int idx)
{
    joining = -1;
    joined = idx;
    if (grown != idx) layout_for(idx, true);      // only if something reset it meanwhile
    refresh_borders();
}

static void denied_end(lv_timer_t *t)
{
    (void)t;
    denied_timer = NULL;
    refresh_borders();
}

void ui_ptt_denied(int idx)
{
    const station_snapshot_t *s = ui_snapshot();
    joining = -1;
    joined = s->joined;                           // whatever the station says we are in
    layout_for(joined, true);                     // back to where we were
    set_border(idx, lv_color_hex(UI_COLOR_RED), 5);
    if (denied_timer) lv_timer_delete(denied_timer);
    denied_timer = lv_timer_create(denied_end, 1200, NULL);
    lv_timer_set_repeat_count(denied_timer, 1);
}

void ui_ptt_transmitting(bool on)
{
    transmitting = on;
    refresh_borders();
}
