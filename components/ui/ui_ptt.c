// PTT screen: four buttons in a 2x2 flex grid. The joined button grows to
// about 2x area (flex_grow 241 against 100, docs/ui.md §7) and transmits
// while held. Join and transmit are the station's decisions; this file
// animates and reports. A strip down the right edge shows the volume (a
// speaker whose waves follow the level, a bar under it); a one-finger
// vertical drag anywhere on the screen sets it (gesture_classify_press).

#include "ui_internal.h"
#include "ui_theme.h"
#include "gesture.h"
#include <stdint.h>
#include <string.h>

#define GROW_BASE   100
#define GROW_JOINED 241
#define GROW_MS     400

#define VOL_W      30            // the volume strip on the right edge
#define VOL_ICON_H 30
#define VOL_BAR_W  10

static lv_obj_t *scr, *rows[2], *btns[STATION_BUTTONS], *labels[STATION_BUTTONS];
static lv_obj_t *vol_icon, *vol_track, *vol_fill;
static int volume = -1;          // the UI's own copy; -1 until the first snapshot

// One finger's press, until it lifts (gesture.h).
static struct { int idx; press_kind_t kind; lv_point_t p0; uint32_t t0; int v0; bool active; } touch;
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

// ---------------------------------------------------------------- volume

// The speaker: a body and cone, then 0-3 waves by level, or a cross at zero.
static void draw_speaker(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target_obj(e), &a);
    int x = a.x1, y = a.y1 + VOL_ICON_H / 2;
    lv_color_t ink = lv_color_hex(UI_COLOR_LIGHT);

    // One triangle for the cone (its apex hidden behind the body) and the body on top:
    // two triangles meeting inside the cone leave an anti-aliased seam.
    lv_draw_triangle_dsc_t cone;
    lv_draw_triangle_dsc_init(&cone);
    cone.color = ink;
    cone.p[0] = (lv_point_precise_t){ x + 1, y };
    cone.p[1] = (lv_point_precise_t){ x + 14, y - 10 };
    cone.p[2] = (lv_point_precise_t){ x + 14, y + 10 };
    lv_draw_triangle(layer, &cone);
    lv_draw_rect_dsc_t body;
    lv_draw_rect_dsc_init(&body);
    body.bg_color = ink;
    lv_area_t box = { x + 3, y - 4, x + 8, y + 4 };
    lv_draw_rect(layer, &body, &box);

    if (volume <= 0) {                                    // muted: a cross where the waves would be
        lv_draw_line_dsc_t l;
        lv_draw_line_dsc_init(&l);
        l.color = lv_color_hex(UI_COLOR_RED);
        l.width = 3;
        l.round_start = l.round_end = 1;
        l.p1 = (lv_point_precise_t){ x + 18, y - 5 }; l.p2 = (lv_point_precise_t){ x + 27, y + 5 };
        lv_draw_line(layer, &l);
        l.p1 = (lv_point_precise_t){ x + 18, y + 5 }; l.p2 = (lv_point_precise_t){ x + 27, y - 5 };
        lv_draw_line(layer, &l);
        return;
    }
    // Concentric arcs around the cone's mouth, one per third of the range: 1-33 one,
    // 34-66 two, 67-100 three. Drawn as short chords (cos/sin of -45..45 degrees in
    // 15-degree steps, x1000) rather than lv_draw_arc, whose wrap through 0 degrees
    // renders broken at this size.
    static const int16_t cs[7][2] = { { 707, -707 }, { 866, -500 }, { 966, -259 }, { 1000, 0 },
                                      { 966, 259 }, { 866, 500 }, { 707, 707 } };
    int waves = volume > 66 ? 3 : volume > 33 ? 2 : 1;
    lv_draw_line_dsc_t l;
    lv_draw_line_dsc_init(&l);
    l.color = ink;
    l.width = 2;
    l.round_start = l.round_end = 1;
    int cx = x + 12;
    for (int w = 0; w < waves; w++) {
        int r = 6 + 4 * w;
        for (int k = 0; k < 6; k++) {
            l.p1 = (lv_point_precise_t){ cx + r * cs[k][0] / 1000, y + r * cs[k][1] / 1000 };
            l.p2 = (lv_point_precise_t){ cx + r * cs[k + 1][0] / 1000, y + r * cs[k + 1][1] / 1000 };
            lv_draw_line(layer, &l);
        }
    }
}

// A percentage of the track, resolved by LVGL's layout: reading the track's height here
// gave 0 when the screen had not been laid out yet, so the bar stayed empty until the
// first drag (bench, 2026-10-26).
static void show_volume(void)
{
    lv_obj_set_height(vol_fill, LV_PCT(volume < 0 ? 0 : volume));
    lv_obj_invalidate(vol_icon);
}

static void set_volume(int v)
{
    if (v == volume) return;
    volume = v;
    show_volume();
    station_cmd_t c = { .kind = STATION_CMD_SET_VOLUME, .arg = v };
    ui_send(&c);
}

// ---------------------------------------------------------------- one finger: press, volume, or nothing

static void send_button(int idx, station_cmd_kind_t kind)
{
    station_cmd_t c = { .kind = kind, .index = (uint8_t)idx };
    ui_send(&c);
}

// Every press on the screen comes here: idx is the button, -1 the background
// and the volume strip. Nothing reaches the station until the press is decided.
static void on_touch(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    lv_point_t p = { 0, 0 };
    if (in) lv_indev_get_point(in, &p);

    if (code == LV_EVENT_PRESSED) {
        touch.idx = idx; touch.kind = PRESS_PENDING; touch.p0 = p;
        touch.t0 = lv_tick_get(); touch.v0 = volume < 0 ? STATION_VOLUME_BOOT : volume; touch.active = true;
        return;
    }
    if (!touch.active) return;
    if (code == LV_EVENT_PRESSING) {
        int dx = p.x - touch.p0.x, dy = p.y - touch.p0.y;
        if (touch.kind == PRESS_PENDING) {
            touch.kind = gesture_classify_press(dx, dy, lv_tick_elaps(touch.t0));
            if (touch.kind == PRESS_BUTTON && touch.idx < 0) touch.kind = PRESS_IGNORE;   // the background has no button
            if (touch.kind == PRESS_BUTTON) send_button(touch.idx, STATION_CMD_BUTTON_DOWN);
        }
        if (touch.kind == PRESS_VOLUME) set_volume(gesture_volume_from_drag(touch.v0, dy));
        return;
    }
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (touch.kind == PRESS_PENDING && touch.idx >= 0) {      // a quick tap: the press it was
            send_button(touch.idx, STATION_CMD_BUTTON_DOWN);
            send_button(touch.idx, STATION_CMD_BUTTON_UP);
        } else if (touch.kind == PRESS_BUTTON) send_button(touch.idx, STATION_CMD_BUTTON_UP);
        touch.active = false;
    }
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
    lv_obj_add_event_cb(scr, on_touch, LV_EVENT_ALL, (void *)(intptr_t)-1);   // gaps and the strip: volume drags only

    // The volume strip: a speaker at the top, the bar below. Nothing in it takes a
    // press for itself, so a drag starting there reaches the screen's handler.
    lv_obj_t *strip = ui_plain(scr);
    lv_obj_set_clickable(strip, false);
    lv_obj_set_size(strip, VOL_W, UI_H);
    lv_obj_set_pos(strip, UI_W - VOL_W, 0);
    vol_icon = ui_plain(strip);
    lv_obj_set_clickable(vol_icon, false);
    lv_obj_set_size(vol_icon, VOL_W, VOL_ICON_H);
    lv_obj_set_pos(vol_icon, 0, 2);
    lv_obj_add_event_cb(vol_icon, draw_speaker, LV_EVENT_DRAW_MAIN, NULL);
    vol_track = lv_obj_create(strip);
    lv_obj_set_clickable(vol_track, false);
    lv_obj_set_scrollable(vol_track, false);
    lv_obj_set_size(vol_track, VOL_BAR_W, UI_H - VOL_ICON_H - 10);
    lv_obj_set_pos(vol_track, (VOL_W - VOL_BAR_W) / 2 - 1, VOL_ICON_H + 4);
    lv_obj_set_style_bg_color(vol_track, lv_color_hex(UI_COLOR_DARK2), 0);
    lv_obj_set_style_bg_opa(vol_track, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(vol_track, 0, 0);
    lv_obj_set_style_radius(vol_track, VOL_BAR_W / 2, 0);
    lv_obj_set_style_pad_all(vol_track, 0, 0);
    vol_fill = lv_obj_create(vol_track);
    lv_obj_set_clickable(vol_fill, false);
    lv_obj_set_scrollable(vol_fill, false);
    lv_obj_set_width(vol_fill, LV_PCT(100));
    lv_obj_set_align(vol_fill, LV_ALIGN_BOTTOM_MID);
    lv_obj_set_style_bg_color(vol_fill, lv_color_hex(UI_COLOR_LIGHT), 0);
    lv_obj_set_style_bg_opa(vol_fill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(vol_fill, 0, 0);
    lv_obj_set_style_radius(vol_fill, VOL_BAR_W / 2, 0);

    lv_obj_t *col = ui_plain(scr);
    lv_obj_set_clickable(col, false);
    lv_obj_set_size(col, UI_W - VOL_W, UI_H);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(col, 4, 0);
    lv_obj_set_style_pad_row(col, 4, 0);

    for (int r = 0; r < 2; r++) {
        rows[r] = ui_plain(col);
        lv_obj_set_clickable(rows[r], false);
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
            lv_obj_add_event_cb(btns[idx], on_touch, LV_EVENT_ALL, (void *)(intptr_t)idx);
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
    if (volume < 0) volume = s->volume ? s->volume : STATION_VOLUME_BOOT;   // after that the UI's own copy leads
    show_volume();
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
