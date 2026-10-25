// Configuration UI: a tree of panes (docs/ui.md §5). Every pane has the same
// frame - Back | title | Save - then an information area over a scrollable
// list. Edits are staged in a local copy; Save commits a pane's fields and
// returns to the parent; Back reverts them.

#include "ui_internal.h"
#include "ui_theme.h"
#include "contracts/station_config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PANE_ROOT, PANE_WIFI, PANE_WIFI_SCAN, PANE_CHANNELS, PANE_CHANNEL, PANE_PALETTE,
       PANE_AUDIO, PANE_KEYBOARD, PANE_SIDETONE, PANE_CHANNEL_LIST };

// Sidetone presets: your own voice in the earpiece. -60 dB is off in the pipeline.
static const struct { const char *name; int db; } sidetone_presets[] = {
    { "Off", -60 }, { "Low", -18 }, { "Medium", -12 }, { "High", -6 },
};
#define SIDETONE_PRESETS 4

static const char *sidetone_name(int db)
{
    for (int k = 0; k < SIDETONE_PRESETS; k++) if (sidetone_presets[k].db == db) return sidetone_presets[k].name;
    static char buf[12];
    snprintf(buf, sizeof buf, "%d dB", db);
    return buf;
}

typedef struct {
    int pane;
    int index;                 // button index for CHANNEL / PALETTE / KEYBOARD on a button field
    int field;                 // station_field_t for KEYBOARD
} frame_t;

static frame_t stack[8];
static int depth;
static station_config_t edit;

static lv_obj_t *scr, *topbar, *title_lbl, *back_btn, *save_btn, *body, *info, *list, *ta, *kb;

// ---------------------------------------------------------------- fields

static const char *field_name(int f)
{
    switch (f) {
    case STATION_FIELD_WIFI_SSID: return "SSID";
    case STATION_FIELD_WIFI_PSK: return "Password";
    case STATION_FIELD_NAME: return "Station name";
    case STATION_FIELD_HOST: return "Server";
    case STATION_FIELD_PORT: return "Port";
    case STATION_FIELD_CERT_FP: return "Certificate";
    case STATION_FIELD_BUTTON_LABEL: return "Label";
    case STATION_FIELD_BUTTON_CHANNEL: return "Channel";
    case STATION_FIELD_BITRATE: return "Bitrate";
    case STATION_FIELD_VOLUME: return "Volume";
    case STATION_FIELD_SIDETONE: return "Sidetone dB";
    }
    return "";
}

static bool field_numeric(int f)
{
    return f == STATION_FIELD_PORT || f == STATION_FIELD_BITRATE || f == STATION_FIELD_VOLUME ||
           f == STATION_FIELD_SIDETONE;
}

static void field_get(const station_config_t *c, int f, int i, char *out, size_t cap)
{
    station_config_get_field(c, f, i, out, cap);
}

static void field_set(station_config_t *c, int f, int i, const char *v)
{
    station_config_set_field(c, f, i, v, atoi(v));
}

// Which fields a pane's Save commits (and Back reverts).
static int pane_fields(const frame_t *fr, int *out)
{
    int n = 0;
    switch (fr->pane) {
    case PANE_WIFI: out[n++] = STATION_FIELD_WIFI_SSID; out[n++] = STATION_FIELD_WIFI_PSK; break;
    case PANE_CHANNEL: out[n++] = STATION_FIELD_BUTTON_LABEL; out[n++] = STATION_FIELD_BUTTON_CHANNEL;
                       out[n++] = STATION_FIELD_BUTTON_COLOR; break;
    case PANE_AUDIO: out[n++] = STATION_FIELD_NAME; out[n++] = STATION_FIELD_HOST; out[n++] = STATION_FIELD_PORT;
                     out[n++] = STATION_FIELD_CERT_FP; out[n++] = STATION_FIELD_BITRATE;
                     out[n++] = STATION_FIELD_VOLUME; out[n++] = STATION_FIELD_SIDETONE; break;
    }
    return n;
}

static void commit_pane(const frame_t *fr)
{
    const station_config_t *cur = &ui_snapshot()->config;
    int fields[8], n = pane_fields(fr, fields);
    bool any = false;
    for (int k = 0; k < n; k++) {
        station_cmd_t c = { .kind = STATION_CMD_SET_FIELD, .field = (uint8_t)fields[k], .index = (uint8_t)fr->index };
        if (fields[k] == STATION_FIELD_BUTTON_COLOR) {
            if (edit.buttons[fr->index].color == cur->buttons[fr->index].color) continue;
            c.arg = edit.buttons[fr->index].color;
        } else {
            char a[STATION_STR_MAX], b[STATION_STR_MAX];
            field_get(&edit, fields[k], fr->index, a, sizeof a);
            field_get(cur, fields[k], fr->index, b, sizeof b);
            if (!strcmp(a, b)) continue;
            snprintf(c.str, sizeof c.str, "%s", a);
            c.arg = atoi(a);
        }
        ui_send(&c);
        any = true;
    }
    if (any) {
        station_cmd_t c = { .kind = STATION_CMD_SAVE_CONFIG };
        ui_send(&c);
    }
}

static void revert_pane(const frame_t *fr)
{
    const station_config_t *cur = &ui_snapshot()->config;
    int fields[8], n = pane_fields(fr, fields);
    for (int k = 0; k < n; k++) {
        if (fields[k] == STATION_FIELD_BUTTON_COLOR) edit.buttons[fr->index].color = cur->buttons[fr->index].color;
        else { char v[STATION_STR_MAX]; field_get(cur, fields[k], fr->index, v, sizeof v); field_set(&edit, fields[k], fr->index, v); }
    }
}

// ---------------------------------------------------------------- navigation

static void render(void);

static void push(int pane, int index, int field)
{
    if (depth >= (int)(sizeof stack / sizeof stack[0])) return;
    stack[depth++] = (frame_t){ pane, index, field };
    render();
}

static void pop(void)
{
    if (depth > 1) depth--;
    render();
}

static frame_t *top(void) { return &stack[depth - 1]; }

static void on_back(lv_event_t *e)
{
    (void)e;
    frame_t *fr = top();
    if (fr->pane == PANE_ROOT) { ui_close_config(); return; }
    revert_pane(fr);
    pop();
}

static void on_save(lv_event_t *e)
{
    (void)e;
    frame_t *fr = top();
    if (fr->pane == PANE_KEYBOARD) {
        field_set(&edit, fr->field, fr->index, lv_textarea_get_text(ta));
        pop();
        return;
    }
    commit_pane(fr);
    pop();
}

// ---------------------------------------------------------------- pane contents

static lv_obj_t *info_line(const char *fmt, const char *a)
{
    char buf[96];
    snprintf(buf, sizeof buf, fmt, a);
    lv_obj_t *l = ui_label(info, buf, ui_font_small, lv_color_white());
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_width(l, LV_PCT(100));
    return l;
}

// One row of the list: a full-width flat button whose label grows to fill
// the row, so anything added after it (the lock icon) lands at the right edge.
static lv_obj_t *item(const char *text, lv_event_cb_t cb, int id)
{
    lv_obj_t *b = lv_button_create(list);
    lv_obj_set_size(b, LV_PCT(100), 44);
    lv_obj_set_style_bg_color(b, lv_color_hex(UI_COLOR_DARK2), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_hor(b, 12, 0);
    lv_obj_set_style_pad_ver(b, 0, 0);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *l = ui_label(b, text, ui_font_body, lv_color_white());
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_flex_grow(l, 1);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, (void *)(intptr_t)id);
    return b;
}

static lv_obj_t *item_kv(const char *key, const char *val, lv_event_cb_t cb, int id)
{
    char buf[96];
    snprintf(buf, sizeof buf, "%s: %s", key, val[0] ? val : "-");
    return item(buf, cb, id);
}

static void lock_icon(lv_obj_t *parent)
{
    // A padlock: an open ring for the shackle over a filled body. Sits after
    // the label in the list button's flex row, so it lands at the right edge.
    lv_obj_t *col = ui_plain(parent);
    lv_obj_set_size(col, 16, 22);
    lv_obj_t *shackle = ui_plain(col);
    lv_obj_set_size(shackle, 10, 11);
    lv_obj_set_pos(shackle, 3, 0);
    lv_obj_set_style_border_width(shackle, 2, 0);
    lv_obj_set_style_border_color(shackle, lv_color_hex(UI_COLOR_LIGHT), 0);
    lv_obj_set_style_radius(shackle, 5, 0);
    lv_obj_t *body_ = ui_plain(col);
    lv_obj_set_size(body_, 16, 12);
    lv_obj_set_pos(body_, 0, 9);
    lv_obj_set_style_bg_color(body_, lv_color_hex(UI_COLOR_LIGHT), 0);
    lv_obj_set_style_bg_opa(body_, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(body_, 3, 0);
}

static void preview_button(lv_obj_t *parent, int i, int w, int h)
{
    lv_color_t bg = ui_palette(edit.buttons[i].color);
    lv_obj_t *b = ui_plain(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(b, 6, 0);
    lv_obj_t *l = ui_label(b, edit.buttons[i].label, ui_font_small, ui_text_on(bg));
    lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(l, w - 6);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(l);
}

static void goto_cb(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    switch (id) {
    case 0: push(PANE_WIFI, 0, 0); break;
    case 1: push(PANE_CHANNELS, 0, 0); break;
    case 2: push(PANE_AUDIO, 0, 0); break;
    case 3: {                                                       // Enable / Disable update: the station restarts
        station_cmd_t c = { .kind = STATION_CMD_UPDATE_MODE, .arg = !ui_snapshot()->update_mode };
        ui_send(&c);
        break;
    }
    }
}

static void wifi_cb(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    if (id == 0) {
        station_cmd_t c = { .kind = STATION_CMD_WIFI_SCAN };
        ui_send(&c);
        push(PANE_WIFI_SCAN, 0, 0);
    } else if (id == 1) push(PANE_KEYBOARD, 0, STATION_FIELD_WIFI_SSID);
    else push(PANE_KEYBOARD, 0, STATION_FIELD_WIFI_PSK);
}

static void scan_cb(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    const station_snapshot_t *s = ui_snapshot();
    if (id < 0 || id >= s->scan_count) return;
    snprintf(edit.wifi_ssid, sizeof edit.wifi_ssid, "%s", s->scan[id].ssid);
    bool secure = s->scan[id].secure;
    pop();                                         // back to the WiFi pane
    if (secure) push(PANE_KEYBOARD, 0, STATION_FIELD_WIFI_PSK);
}

static void channels_cb(lv_event_t *e) { push(PANE_CHANNEL, (int)(intptr_t)lv_event_get_user_data(e), 0); }

static void channel_cb(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    int i = top()->index;
    if (id == 0) push(PANE_KEYBOARD, i, STATION_FIELD_BUTTON_LABEL);
    else if (id == 1) push(PANE_CHANNEL_LIST, i, 0);
    else push(PANE_PALETTE, i, 0);
}

static void channel_list_cb(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    int i = top()->index;
    const station_snapshot_t *s = ui_snapshot();
    if (id < 0) { push(PANE_KEYBOARD, i, STATION_FIELD_BUTTON_CHANNEL); return; }     // "Custom name..."
    if (id >= s->channel_count) return;
    snprintf(edit.buttons[i].channel, sizeof edit.buttons[i].channel, "%s", s->channels[id].path);
    pop();
}

static void palette_cb(lv_event_t *e)
{
    edit.buttons[top()->index].color = (uint8_t)(intptr_t)lv_event_get_user_data(e);
    pop();
}

static void audio_cb(lv_event_t *e)
{
    static const int fields[] = { STATION_FIELD_NAME, STATION_FIELD_HOST, STATION_FIELD_PORT, STATION_FIELD_CERT_FP,
                                  STATION_FIELD_BITRATE, STATION_FIELD_VOLUME, STATION_FIELD_SIDETONE };
    int field = fields[(int)(intptr_t)lv_event_get_user_data(e)];
    if (field == STATION_FIELD_SIDETONE) push(PANE_SIDETONE, 0, 0);
    else push(PANE_KEYBOARD, 0, field);
}

static void sidetone_cb(lv_event_t *e)
{
    edit.sidetone_db = (int8_t)sidetone_presets[(int)(intptr_t)lv_event_get_user_data(e)].db;
    pop();
}

static void kb_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) on_save(e);
    else if (code == LV_EVENT_CANCEL) on_back(e);
}

static void render_info(void)
{
    const station_snapshot_t *s = ui_snapshot();
    frame_t *fr = top();
    char buf[96];
    lv_obj_clean(info);
    switch (fr->pane) {
    case PANE_ROOT:
        if (s->wifi_connected) { snprintf(buf, sizeof buf, "Connected, %s", s->ip); info_line("WiFi: %s", buf); }
        else if (s->reason[0] && !s->wifi_connected && (s->state == STATION_STATE_WIFI_FAILED || s->state == STATION_STATE_WIFI_CONNECTING || s->state == STATION_STATE_BACKOFF))
             { snprintf(buf, sizeof buf, "not connected - %s", s->reason); info_line("WiFi: %s", buf); }
        else info_line("WiFi: %s", "not connected");
        info_line("Station: %s", s->config.name[0] ? s->config.name : "-");
        if (s->state == STATION_STATE_UPDATE) {                        // the page's address on its own line, unbroken
            info_line("Status: %s", ui_state_text(s->state));
            if (s->reason[0]) info_line("Upload at %s", s->reason);
            if (s->version[0]) info_line("Firmware: %s", s->version);
            break;
        }
        if (s->reason[0] && s->wifi_connected) { snprintf(buf, sizeof buf, "%s - %s", ui_state_text(s->state), s->reason); info_line("Status: %s", buf); }
        else info_line("Status: %s", ui_state_text(s->state));
        if (s->mem_internal_free) {
            if (s->mem_psram_free) snprintf(buf, sizeof buf, "%u KB + %u.%u MB PSRAM free", (unsigned)s->mem_internal_free / 1024, (unsigned)s->mem_psram_free >> 20, ((unsigned)s->mem_psram_free >> 10 & 1023) * 10 / 1024);
            else snprintf(buf, sizeof buf, "%u KB resident", (unsigned)s->mem_internal_free / 1024);
            info_line("Memory: %s", buf);
        }
        break;
    case PANE_WIFI:
        info_line("SSID: %s", edit.wifi_ssid[0] ? edit.wifi_ssid : "-");
        if (!s->wifi_connected && s->reason[0]) { snprintf(buf, sizeof buf, "not connected - %s", s->reason); info_line("Status: %s", buf); }
        else info_line("Status: %s", s->wifi_connected ? "connected" : "not connected");
        info_line("IP: %s", s->wifi_connected ? s->ip : "-");
        break;
    case PANE_WIFI_SCAN:
        if (s->scan_count == 0) info_line("%s", "Scanning...");
        else { snprintf(buf, sizeof buf, "%u networks found", s->scan_count); info_line("%s", buf); }
        info_line("%s", "Secured networks ask for a password");
        break;
    case PANE_CHANNELS: {
        lv_obj_t *row = ui_plain(info);
        lv_obj_set_size(row, LV_PCT(100), 60);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        for (int i = 0; i < STATION_BUTTONS; i++) preview_button(row, i, 64, 48);
        break;
    }
    case PANE_CHANNEL_LIST:
        if (s->channel_count) { snprintf(buf, sizeof buf, "%u channels on the server", s->channel_count); info_line("%s", buf); }
        else info_line("%s", "Not connected: type a name instead");
        info_line("Current: %s", edit.buttons[fr->index].channel[0] ? edit.buttons[fr->index].channel : "-");
        break;
    case PANE_CHANNEL:
    case PANE_PALETTE: {
        lv_obj_t *row = ui_plain(info);
        lv_obj_set_size(row, LV_PCT(100), 70);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        preview_button(row, fr->index, 96, 64);
        break;
    }
    case PANE_SIDETONE:
        info_line("Sidetone: %s", sidetone_name(edit.sidetone_db));
        info_line("%s", "Your own voice in the earpiece.");
        info_line("%s", "A handset feels dead without it.");
        break;
    case PANE_AUDIO:
        snprintf(buf, sizeof buf, "%s:%u", edit.host[0] ? edit.host : "-", edit.port);
        info_line("Server: %s", buf);
        info_line("Name: %s", edit.name[0] ? edit.name : "-");
        if (s->max_bandwidth && s->effective_bitrate < s->config.bitrate)
            snprintf(buf, sizeof buf, "%u kbps (server limit: using %u)", (unsigned)s->config.bitrate / 1000, (unsigned)s->effective_bitrate / 1000);
        else snprintf(buf, sizeof buf, "%u kbps", (unsigned)(s->effective_bitrate ? s->effective_bitrate : s->config.bitrate) / 1000);
        info_line("Bitrate: %s", buf);
        if (s->version[0]) info_line("Firmware: %s", s->version);
        break;
    }
}

static void render_list(void)
{
    const station_snapshot_t *s = ui_snapshot();
    frame_t *fr = top();
    char v[STATION_STR_MAX];
    lv_obj_clean(list);
    switch (fr->pane) {
    case PANE_ROOT:
        item("WiFi configuration", goto_cb, 0);
        item("Channel configuration", goto_cb, 1);
        item("Audio configuration", goto_cb, 2);
        item(s->update_mode ? "Disable update" : "Enable update", goto_cb, 3);
        break;
    case PANE_WIFI:
        item("Scan", wifi_cb, 0);
        item("Custom SSID", wifi_cb, 1);
        item("Password", wifi_cb, 2);
        break;
    case PANE_WIFI_SCAN:
        for (int i = 0; i < s->scan_count; i++) {
            lv_obj_t *b = item(s->scan[i].ssid, scan_cb, i);
            if (s->scan[i].secure) lock_icon(b);
        }
        break;
    case PANE_CHANNELS:
        for (int i = 0; i < STATION_BUTTONS; i++) {
            char key[16];
            snprintf(key, sizeof key, "Button %d", i + 1);
            item_kv(key, edit.buttons[i].label, channels_cb, i);
        }
        break;
    case PANE_CHANNEL:
        item_kv("Label", edit.buttons[fr->index].label, channel_cb, 0);
        item_kv("Channel", edit.buttons[fr->index].channel, channel_cb, 1);
        item("Color", channel_cb, 2);
        break;
    case PANE_PALETTE: {
        lv_obj_t *wrap = ui_plain(list);
        lv_obj_set_size(wrap, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(wrap, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_style_pad_all(wrap, 6, 0);
        lv_obj_set_style_pad_row(wrap, 6, 0);
        lv_obj_set_style_pad_column(wrap, 6, 0);
        for (int k = 0; k < UI_PALETTE_N; k++) {
            lv_obj_t *b = lv_button_create(wrap);
            lv_obj_set_size(b, 66, 40);
            lv_obj_set_style_bg_color(b, ui_palette((uint8_t)k), 0);
            lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
            lv_obj_set_style_shadow_width(b, 0, 0);
            lv_obj_set_style_radius(b, 6, 0);
            if (k == edit.buttons[fr->index].color) {
                lv_obj_set_style_border_color(b, lv_color_white(), 0);
                lv_obj_set_style_border_width(b, 3, 0);
            }
            lv_obj_add_event_cb(b, palette_cb, LV_EVENT_CLICKED, (void *)(intptr_t)k);
        }
        break;
    }
    case PANE_AUDIO: {
        static const int fields[] = { STATION_FIELD_NAME, STATION_FIELD_HOST, STATION_FIELD_PORT, STATION_FIELD_CERT_FP,
                                      STATION_FIELD_BITRATE, STATION_FIELD_VOLUME, STATION_FIELD_SIDETONE };
        for (int k = 0; k < 7; k++) {
            if (fields[k] == STATION_FIELD_SIDETONE) { item_kv("Sidetone", sidetone_name(edit.sidetone_db), audio_cb, k); continue; }
            field_get(&edit, fields[k], 0, v, sizeof v);
            item_kv(field_name(fields[k]), v, audio_cb, k);
        }
        break;
    }
    case PANE_CHANNEL_LIST:
        for (int k = 0; k < s->channel_count; k++) {
            char text[80];
            snprintf(text, sizeof text, "%s%s", s->channels[k].path,
                     !strcmp(s->channels[k].path, edit.buttons[fr->index].channel) ? "   (current)" : "");
            item(text, channel_list_cb, k);
        }
        item("Custom name...", channel_list_cb, -1);
        break;
    case PANE_SIDETONE:
        for (int k = 0; k < SIDETONE_PRESETS; k++) {
            char text[32];
            snprintf(text, sizeof text, "%s%s", sidetone_presets[k].name,
                     sidetone_presets[k].db == edit.sidetone_db ? "   (current)" : "");
            item(text, sidetone_cb, k);
        }
        break;
    }
}

static void render_keyboard(void)
{
    frame_t *fr = top();
    char v[STATION_STR_MAX];
    field_get(&edit, fr->field, fr->index, v, sizeof v);
    lv_textarea_set_text(ta, v);
    lv_textarea_set_accepted_chars(ta, field_numeric(fr->field) ? "0123456789-" : NULL);
    lv_keyboard_set_mode(kb, field_numeric(fr->field) ? LV_KEYBOARD_MODE_NUMBER : LV_KEYBOARD_MODE_TEXT_LOWER);
}

// A desktop keyboard, routed by the host: the same edits the on-screen keys make, through the
// same text area, so accepted characters and the length limit apply unchanged.
bool ui_config_key(uint32_t key)
{
    if (depth == 0 || top()->pane != PANE_KEYBOARD) return false;
    switch (key) {
    case LV_KEY_BACKSPACE: lv_textarea_delete_char(ta); break;
    case LV_KEY_ENTER:     lv_obj_send_event(kb, LV_EVENT_READY, NULL); break;
    case LV_KEY_ESC:       lv_obj_send_event(kb, LV_EVENT_CANCEL, NULL); break;
    default:               if (key >= ' ' && key != 127) lv_textarea_add_char(ta, key); break;
    }
    return true;
}

static const char *pane_title(const frame_t *fr)
{
    static char buf[24];
    switch (fr->pane) {
    case PANE_ROOT: return "Configuration";
    case PANE_WIFI: return "WiFi";
    case PANE_WIFI_SCAN: return "Networks";
    case PANE_CHANNELS: return "Channels";
    case PANE_CHANNEL: snprintf(buf, sizeof buf, "Button %d", fr->index + 1); return buf;
    case PANE_PALETTE: return "Color";
    case PANE_AUDIO: return "Audio";
    case PANE_KEYBOARD: return field_name(fr->field);
    case PANE_SIDETONE: return "Sidetone";
    case PANE_CHANNEL_LIST: return "Channel";
    }
    return "";
}

static void render(void)
{
    frame_t *fr = top();
    lv_label_set_text(title_lbl, pane_title(fr));
    bool keyboard = fr->pane == PANE_KEYBOARD;
    bool saveable = keyboard || fr->pane == PANE_WIFI || fr->pane == PANE_CHANNEL || fr->pane == PANE_AUDIO;
    if (saveable) lv_obj_set_hidden(save_btn, false); else lv_obj_set_hidden(save_btn, true);
    if (keyboard) {
        lv_obj_set_hidden(info, true);
        lv_obj_set_hidden(list, true);
        lv_obj_set_hidden(ta, false);
        lv_obj_set_hidden(kb, false);
        render_keyboard();
    } else {
        lv_obj_set_hidden(ta, true);
        lv_obj_set_hidden(kb, true);
        lv_obj_set_hidden(info, false);
        lv_obj_set_hidden(list, false);
        render_info();
        render_list();
    }
}

// ---------------------------------------------------------------- build

void ui_config_build(void)
{
    scr = lv_obj_create(NULL);
    ui_theme_screen(scr);

    topbar = ui_plain(scr);
    lv_obj_set_size(topbar, UI_W, UI_TOPBAR_H);
    lv_obj_set_style_bg_color(topbar, lv_color_hex(UI_COLOR_DARK2), 0);
    lv_obj_set_style_bg_opa(topbar, LV_OPA_COVER, 0);
    back_btn = ui_button(topbar, "Back", lv_color_hex(UI_COLOR_LIGHT), lv_color_black());
    lv_obj_set_size(back_btn, 64, UI_TOPBAR_H - 8);
    lv_obj_align(back_btn, LV_ALIGN_LEFT_MID, 4, 0);
    lv_obj_add_event_cb(back_btn, on_back, LV_EVENT_CLICKED, NULL);
    save_btn = ui_button(topbar, "Save", lv_color_hex(UI_COLOR_LIGHT), lv_color_black());
    lv_obj_set_size(save_btn, 64, UI_TOPBAR_H - 8);
    lv_obj_align(save_btn, LV_ALIGN_RIGHT_MID, -4, 0);
    lv_obj_add_event_cb(save_btn, on_save, LV_EVENT_CLICKED, NULL);
    title_lbl = ui_label(topbar, "", ui_font_body, lv_color_hex(UI_COLOR_LIGHT));
    lv_obj_align(title_lbl, LV_ALIGN_CENTER, 0, 0);

    body = ui_plain(scr);
    lv_obj_set_pos(body, 0, UI_TOPBAR_H);
    lv_obj_set_size(body, UI_W, UI_H - UI_TOPBAR_H);

    info = ui_plain(body);
    lv_obj_set_size(info, UI_W, UI_INFO_H);
    lv_obj_set_flex_flow(info, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(info, 8, 0);
    lv_obj_set_style_pad_row(info, 4, 0);

    list = lv_obj_create(body);                    // a scrollable flex column
    lv_obj_set_pos(list, 0, UI_INFO_H);
    lv_obj_set_size(list, UI_W, UI_H - UI_TOPBAR_H - UI_INFO_H);
    lv_obj_set_style_bg_color(list, lv_color_hex(UI_COLOR_DARK2), 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_radius(list, 0, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 2, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);

    ta = lv_textarea_create(body);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_max_length(ta, STATION_STR_MAX - 1);
    lv_obj_set_pos(ta, 4, 4);
    lv_obj_set_size(ta, UI_W - 8, 36);
    lv_obj_set_style_text_font(ta, ui_font_body, 0);

    kb = lv_keyboard_create(body);
    lv_obj_set_align(kb, LV_ALIGN_TOP_LEFT);        // LVGL bottom-aligns keyboards; an offset then pushes it off-screen
    lv_obj_set_pos(kb, 0, 44);
    lv_obj_set_size(kb, UI_W, UI_H - UI_TOPBAR_H - 44);
    lv_keyboard_set_textarea(kb, ta);
    lv_obj_add_event_cb(kb, kb_cb, LV_EVENT_ALL, NULL);
    lv_obj_set_hidden(ta, true);
    lv_obj_set_hidden(kb, true);

    depth = 0;
}

lv_obj_t *ui_config_screen(void) { return scr; }

void ui_config_open(void)
{
    edit = ui_snapshot()->config;
    depth = 1;
    stack[0] = (frame_t){ PANE_ROOT, 0, 0 };
    render();
}

void ui_config_update(const station_evt_t *ev)
{
    if (depth == 0) return;
    frame_t *fr = top();
    if (fr->pane == PANE_KEYBOARD) return;
    if (ev->kind == STATION_EVT_SCAN_RESULT && fr->pane == PANE_WIFI_SCAN) { render_info(); render_list(); return; }
    if (ev->kind == STATION_EVT_CHANNEL_LIST && fr->pane == PANE_CHANNEL_LIST) { render_info(); render_list(); return; }
    if (ev->kind == STATION_EVT_STATUS && fr->pane != PANE_ROOT) return;           // only the root pane shows memory
    render_info();
}

void ui_config_debug_goto(int pane, int index)
{
    int field = 0;
    if (pane == PANE_KEYBOARD) field = index, index = 0;
    push(pane, index, field);
}
