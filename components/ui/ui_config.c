// Configuration UI: a tree of panes (docs/ui.md §5). Every pane has the same
// frame - Back | title | Save - then an information area over a scrollable
// list. Edits are staged in a local copy; Save commits a pane's fields and
// returns to the parent; Back reverts them.

#include "ui_internal.h"
#include "ui_theme.h"
#include "contracts/station_config.h"
#include "contracts/station_schema.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

enum { PANE_ROOT, PANE_WIFI, PANE_WIFI_SCAN, PANE_CHANNELS, PANE_CHANNEL, PANE_PALETTE,
       PANE_GROUP, PANE_KEYBOARD, PANE_SIDETONE, PANE_CHANNEL_LIST, PANE_CHOICE, PANE_SERVER, PANE_SLIDER,
       PANE_TOKENS, PANE_TOKEN_DELETE };   // PANE_GROUP: index = station_groups() index

// Sidetone presets (contracts/station_schema.c): your own voice in the earpiece; -60 dB is off.
static const char *sidetone_name(int db)
{
    for (int k = 0; k < STATION_DB_PRESETS; k++) if (station_db_presets[k].db == db) return station_db_presets[k].name;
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
static int32_t slider_val;          // the slider pane's value until Save puts it in `edit`

// ---------------------------------------------------------------- fields

// Local time to the minute (the status tick re-renders the root pane every 5 s), or
// "not set" until SNTP has run: the stations have no battery-backed clock.
static const char *clock_text(void)
{
    static char buf[32];
    time_t t = time(NULL);
    if (t < 1577836800) return "not set";
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(buf, sizeof buf, "%a %b %-d %H:%M", &tm);
    return buf;
}

// Labels and kinds come from the schema, so the panes and the remote page agree.
static const char *field_name(int f)
{
    const station_schema_t *e = station_schema_find((station_field_t)f);
    return e ? e->label : "";
}

static bool field_numeric(int f)
{
    const station_schema_t *e = station_schema_find((station_field_t)f);
    return e && station_kind_numeric(e->kind);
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
    case PANE_SERVER: out[n++] = STATION_FIELD_HOST; out[n++] = STATION_FIELD_PORT; out[n++] = STATION_FIELD_CERT_FP; break;
    case PANE_TOKENS: out[n++] = STATION_FIELD_ACCESS_TOKENS; break;
    case PANE_CHANNEL: out[n++] = STATION_FIELD_BUTTON_LABEL; out[n++] = STATION_FIELD_BUTTON_CHANNEL;
                       out[n++] = STATION_FIELD_BUTTON_COLOR; break;
    case PANE_GROUP: {                                                // every non-button field of the group
        size_t ng = 0, nf = 0;
        const station_group_t *g = station_groups(&ng);
        const station_schema_t *sc = station_schema(&nf);
        for (size_t k = 0; k < nf && n < 16; k++)
            if (!sc[k].per_button && fr->index < (int)ng && !strcmp(sc[k].group, g[fr->index].id)) out[n++] = sc[k].field;
        break;
    }
    }
    return n;
}

static void commit_pane(const frame_t *fr)
{
    const station_config_t *cur = &ui_snapshot()->config;
    int fields[16], n = pane_fields(fr, fields);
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
    int fields[16], n = pane_fields(fr, fields);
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
        if (fr->field == STATION_FIELD_ACCESS_TOKENS)              // a new code joins the list; empty or already there: nothing
            station_tokens_add(edit.access_tokens, sizeof edit.access_tokens, lv_textarea_get_text(ta));
        else field_set(&edit, fr->field, fr->index, lv_textarea_get_text(ta));
        pop();
        return;
    }
    if (fr->pane == PANE_SLIDER) {                       // staged like a typed value: the group's Save commits it
        station_config_set_field(&edit, fr->field, fr->index, NULL, slider_val);
        pop();
        return;
    }
    // The parent pane goes on screen before the station gets the commands: it saves at a
    // higher priority on this core, and a reconnect or a server search can hold the CPU for
    // seconds, during which nothing here would be drawn.
    frame_t f = *fr;
    pop();
    lv_refr_now(NULL);
    commit_pane(&f);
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
    ui_row_pressed_style(b);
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

// The server as staged: an address, or found on the network - the pinned one, by name when the
// last discovery saw it, or any one that answers alone.
static const station_server_t *pinned_server(void)
{
    const station_snapshot_t *s = ui_snapshot();
    for (int k = 0; edit.cert_fp[0] && k < s->server_count; k++)
        if (!strcasecmp(s->servers[k].cert_fp, edit.cert_fp)) return &s->servers[k];
    return NULL;
}

static const char *server_text(void)
{
    static char buf[72];
    const station_server_t *p = pinned_server();
    if (edit.host[0]) snprintf(buf, sizeof buf, "%s:%u", edit.host, edit.port);
    else if (p) snprintf(buf, sizeof buf, "%s (pinned)", p->name[0] ? p->name : p->host);
    else snprintf(buf, sizeof buf, "%s", edit.cert_fp[0] ? "pinned, found on the network" : "found automatically");
    return buf;
}

static const char *pin_text(void)
{
    static char buf[48];
    const station_server_t *p = pinned_server();
    if (!edit.cert_fp[0]) return "none - any server alone";
    if (p && p->name[0]) snprintf(buf, sizeof buf, "%s (%.8s)", p->name, edit.cert_fp);
    else snprintf(buf, sizeof buf, "%.16s...", edit.cert_fp);
    return buf;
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

// The root list is the schema's groups: WiFi and the buttons have their own flows, any
// other group is a generic pane of its fields. id 100 is the remote-configuration entry.
static void goto_cb(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    size_t ng = 0;
    const station_group_t *g = station_groups(&ng);
    if (id >= 0 && id < (int)ng) {
        if (!strcmp(g[id].id, "wifi")) push(PANE_WIFI, 0, 0);
        else if (!strcmp(g[id].id, "channels")) push(PANE_CHANNELS, 0, 0);
        else push(PANE_GROUP, id, 0);
        return;
    }
    switch (id) {
    case 100: {                                                       // Enable / Disable remote configuration: the station restarts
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

// Access tokens: "Add" types a new code, "Delete" lists them; a code tapped there is removed.
enum { TOKEN_ADD = -1, TOKEN_DELETE = -2 };
static void tokens_cb(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    if (id == TOKEN_ADD) push(PANE_KEYBOARD, 0, STATION_FIELD_ACCESS_TOKENS);
    else if (id == TOKEN_DELETE) push(PANE_TOKEN_DELETE, 0, STATION_FIELD_ACCESS_TOKENS);
}

static void token_delete_cb(lv_event_t *e)
{
    station_tokens_remove(edit.access_tokens, sizeof edit.access_tokens, (int)(intptr_t)lv_event_get_user_data(e));
    pop();                                         // back to the list, which shows what is left
}

static const char *tokens_text(const char *list)
{
    static char buf[16];
    int n = station_tokens_count(list);
    if (n == 0) return "none";
    snprintf(buf, sizeof buf, "%d token%s", n, n == 1 ? "" : "s");
    return buf;
}

// A field on the Channel or Audio pane: the schema's kind picks the editor.
static void field_cb(lv_event_t *e)
{
    int field = (int)(intptr_t)lv_event_get_user_data(e);
    const station_schema_t *sc = station_schema_find((station_field_t)field);
    int i = sc && sc->per_button ? top()->index : 0;
    if (!sc) return;
    if (field == STATION_FIELD_HOST) { push(PANE_SERVER, 0, 0); return; }   // found servers, or an address
    switch (sc->kind) {
    case STATION_KIND_CHANNEL: push(PANE_CHANNEL_LIST, i, 0); break;
    case STATION_KIND_PALETTE: push(PANE_PALETTE, i, 0); break;
    case STATION_KIND_DB:      push(PANE_SIDETONE, 0, 0); break;
    case STATION_KIND_CHOICE:  push(PANE_CHOICE, i, field); break;
    case STATION_KIND_TOKENS:  push(PANE_TOKENS, 0, field); break;
    case STATION_KIND_SLIDER: {
        char v[16];
        field_get(&edit, field, i, v, sizeof v);
        slider_val = atoi(v);
        push(PANE_SLIDER, i, field);
        break;
    }
    default:                   push(PANE_KEYBOARD, i, field); break;
    }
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

// The Server pane: a server found (pinned: the station follows it to any address), a scan,
// a typed address, or whichever one server answers.
enum { SERVER_SCAN = -1, SERVER_CUSTOM = -2, SERVER_AUTO = -3 };
static void render_info(void);
static void render_list(void);

// The slider pane: the value in the information area, a slider, and - / + for exact steps of
// a hundredth of the range (at least 1). Save puts the value in `edit`; Back leaves it.
static lv_obj_t *slider_obj;
static int slider_step(const station_schema_t *sc) { int s = (int)(sc->max - sc->min) / 100; return s < 1 ? 1 : s; }
static void slider_set(int32_t v)
{
    const station_schema_t *sc = station_schema_find((station_field_t)top()->field);
    if (!sc) return;
    slider_val = v < sc->min ? sc->min : v > sc->max ? sc->max : v;
    render_info();
}
static void slider_cb(lv_event_t *e) { slider_set(lv_slider_get_value(lv_event_get_target_obj(e))); }
static void step_cb(lv_event_t *e)
{
    const station_schema_t *sc = station_schema_find((station_field_t)top()->field);
    if (!sc) return;
    slider_set(slider_val + (int)(intptr_t)lv_event_get_user_data(e) * slider_step(sc));
    if (slider_obj) lv_slider_set_value(slider_obj, slider_val, LV_ANIM_OFF);
}
static const char *with_unit(const station_schema_t *sc, int32_t v)
{
    static char buf[24];
    snprintf(buf, sizeof buf, "%ld%s%s", (long)v, sc && sc->unit ? " " : "", sc && sc->unit ? sc->unit : "");
    return buf;
}
static void server_cb(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    const station_snapshot_t *s = ui_snapshot();
    if (id == SERVER_SCAN) { station_cmd_t c = { .kind = STATION_CMD_SERVER_SCAN }; ui_send(&c); return; }
    if (id == SERVER_CUSTOM) { push(PANE_KEYBOARD, 0, STATION_FIELD_HOST); return; }
    if (id == SERVER_AUTO) { edit.host[0] = 0; edit.cert_fp[0] = 0; }
    else if (id >= 0 && id < s->server_count) {
        edit.host[0] = 0;
        snprintf(edit.cert_fp, sizeof edit.cert_fp, "%s", s->servers[id].cert_fp);
        edit.port = s->servers[id].port;
    } else return;
    render_info();
    render_list();
}

static void palette_cb(lv_event_t *e)
{
    edit.buttons[top()->index].color = (uint8_t)(intptr_t)lv_event_get_user_data(e);
    pop();
}

// A choice field: the option picked becomes the field's index value.
static void choice_cb(lv_event_t *e)
{
    frame_t *fr = top();
    station_config_set_field(&edit, fr->field, fr->index, NULL, (int32_t)(intptr_t)lv_event_get_user_data(e));
    pop();
}

static const char *choice_name(int field, int index)
{
    const station_schema_t *sc = station_schema_find((station_field_t)field);
    char v[8];
    field_get(&edit, field, index, v, sizeof v);
    int k = atoi(v);
    return sc && k >= 0 && k < sc->n_choices ? sc->choices[k] : v[0] ? "?" : "";
}

static void sidetone_cb(lv_event_t *e)
{
    edit.sidetone_db = station_db_presets[(int)(intptr_t)lv_event_get_user_data(e)].db;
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
        if (s->state != STATION_STATE_UPDATE) info_line("Station: %s", s->config.name[0] ? s->config.name : "-");
        if (s->state == STATION_STATE_UPDATE) {                        // the page's address on its own line, unbroken;
            info_line("Status: %s", ui_state_text(s->state));         // four lines fit, so the name (on the page) is left out
            if (s->reason[0]) info_line("Configure at %s", s->reason);
            if (s->version[0]) info_line("Firmware: %s", s->version);
            break;
        }
        if (s->reason[0] && s->wifi_connected) { snprintf(buf, sizeof buf, "%s - %s", ui_state_text(s->state), s->reason); info_line("Status: %s", buf); }
        else info_line("Status: %s", ui_state_text(s->state));
        info_line("Clock: %s", clock_text());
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
    case PANE_CHOICE: {
        const station_schema_t *sc = station_schema_find((station_field_t)fr->field);
        if (sc) { snprintf(buf, sizeof buf, "%s: %s", sc->label, choice_name(fr->field, fr->index)); info_line("%s", buf); }
        if (sc && sc->help) info_line("%s", sc->help);
        break;
    }
    case PANE_SERVER:
        if (edit.host[0]) { snprintf(buf, sizeof buf, "%s:%u", edit.host, edit.port); info_line("Address: %s", buf); }
        else info_line("Address: %s", "found on the network");
        info_line("Pinned: %s", pin_text());
        if (s->server_scanning) info_line("%s", "Searching the network...");
        else if (s->server_count) { snprintf(buf, sizeof buf, "%u found on the network", s->server_count); info_line("%s", buf); }
        else info_line("%s", "Scan lists the servers on the network");
        if (s->reason[0] && s->wifi_connected) { snprintf(buf, sizeof buf, "%s - %s", ui_state_text(s->state), s->reason); info_line("Status: %s", buf); }
        else info_line("Status: %s", ui_state_text(s->state));
        break;
    case PANE_SLIDER: {
        const station_schema_t *sc = station_schema_find((station_field_t)fr->field);
        if (!sc) break;
        snprintf(buf, sizeof buf, "%s: %s", sc->label, with_unit(sc, slider_val));
        lv_obj_t *l = info_line("%s", buf);
        lv_obj_set_style_text_font(l, ui_font_body, 0);
        if (sc->help) info_line("%s", sc->help);
        snprintf(buf, sizeof buf, "%ld to %s", (long)sc->min, with_unit(sc, sc->max));
        info_line("Range: %s", buf);
        break;
    }
    case PANE_TOKENS:
    case PANE_TOKEN_DELETE: {
        int n = station_tokens_count(edit.access_tokens);
        snprintf(buf, sizeof buf, "%d of %d tokens", n, STATION_TOKENS_MAX);
        info_line("%s", buf);
        if (n == 0) { info_line("%s", "Locked channels on the server refuse"); info_line("%s", "this station until it has their token."); break; }
        if (fr->pane == PANE_TOKEN_DELETE) { info_line("%s", "Tap a token to delete it."); break; }
        char list_text[STATION_TOKENS_LIST + 2 * STATION_TOKENS_MAX], t[STATION_TOKEN_LEN + 1];
        size_t k = 0;
        list_text[0] = 0;
        for (int j = 0; j < n && station_tokens_get(edit.access_tokens, j, t, sizeof t); j++)
            k += (size_t)snprintf(list_text + k, sizeof list_text - k, "%s%s", j ? ",  " : "", t);
        lv_obj_t *l = ui_label(info, list_text, ui_font_small, lv_color_white());
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);              // wraps; past the area's last line, dots
        lv_obj_set_size(l, LV_PCT(100), UI_INFO_H - 44);
        break;
    }
    case PANE_SIDETONE:
        info_line("Sidetone: %s", sidetone_name(edit.sidetone_db));
        info_line("%s", "Your own voice in the earpiece.");
        info_line("%s", "A handset feels dead without it.");
        break;
    case PANE_GROUP: {
        size_t ng = 0;
        const station_group_t *g = station_groups(&ng);
        if (fr->index < (int)ng && !strcmp(g[fr->index].id, "system")) {
            info_line("Clock: %s", clock_text());
            if (edit.syslog_to == STATION_SYSLOG_SERVER) {
                if (s->server_addr[0]) snprintf(buf, sizeof buf, "the server, %s:%u", s->server_addr, STATION_SYSLOG_SERVER_PORT);
                else snprintf(buf, sizeof buf, "the server, once found");
                info_line("Syslog: %s", buf);
            } else if (edit.syslog_to == STATION_SYSLOG_ADDRESS && edit.syslog_host[0]) {
                snprintf(buf, sizeof buf, "%s:%u", edit.syslog_host, edit.syslog_port); info_line("Syslog: %s", buf);
            } else info_line("Syslog: %s", "off");
            info_line("Firmware: %s", s->version);
            break;
        }
        if (fr->index < (int)ng && !strcmp(g[fr->index].id, "gate")) {
            info_line("Mic gate: %s", edit.gate ? "on" : "off");
            snprintf(buf, sizeof buf, "%d dBFS, closing 3 dB under", edit.gate_level_dbfs);
            info_line("Opens at %s", buf);
            snprintf(buf, sizeof buf, "attack %u ms, hold %u, release %u", edit.gate_attack_ms, edit.gate_hold_ms, edit.gate_release_ms);
            info_line("Timing: %s", buf);
            info_line("%s", "Your own voice in the earpiece is not gated.");
            break;
        }
        if (fr->index >= (int)ng || strcmp(g[fr->index].id, "audio")) { info_line("%s", g[fr->index < (int)ng ? fr->index : 0].title); info_line("Firmware: %s", s->version); break; }
        info_line("Server: %s", server_text());
        info_line("Name: %s", edit.name[0] ? edit.name : "-");
        if (s->max_bandwidth && s->effective_bitrate < s->config.bitrate)
            snprintf(buf, sizeof buf, "%u kbps (server limit: using %u)", (unsigned)s->config.bitrate / 1000, (unsigned)s->effective_bitrate / 1000);
        else snprintf(buf, sizeof buf, "%u kbps", (unsigned)(s->effective_bitrate ? s->effective_bitrate : s->config.bitrate) / 1000);
        info_line("Bitrate: %s", buf);
        if (s->version[0]) info_line("Firmware: %s", s->version);
        break;
    }
    }
}

static void render_list(void)
{
    slider_obj = NULL;                                   // the list is rebuilt: the old one is gone
    const station_snapshot_t *s = ui_snapshot();
    frame_t *fr = top();
    char v[STATION_STR_MAX];
    lv_obj_clean(list);
    switch (fr->pane) {
    case PANE_ROOT:
    {
        size_t ng = 0;
        const station_group_t *g = station_groups(&ng);
        for (size_t k = 0; k < ng; k++) item(g[k].title, goto_cb, (int)k);
        item(s->update_mode ? "Disable remote configuration" : "Enable remote configuration", goto_cb, 100);
        break;
    }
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
    case PANE_CHANNEL: {                                            // every per-button field in the schema
        size_t n = 0;
        const station_schema_t *sc = station_schema(&n);
        for (size_t k = 0; k < n; k++) {
            if (!sc[k].per_button) continue;
            if (sc[k].kind == STATION_KIND_PALETTE) { item(sc[k].label, field_cb, sc[k].field); continue; }
            field_get(&edit, sc[k].field, fr->index, v, sizeof v);
            item_kv(sc[k].label, v, field_cb, sc[k].field);
        }
        break;
    }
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
            lv_obj_set_style_border_color(b, lv_color_hex(UI_COLOR_LIGHT), LV_STATE_PRESSED);
            lv_obj_set_style_border_width(b, 3, LV_STATE_PRESSED);
            lv_obj_set_style_recolor_opa(b, LV_OPA_TRANSP, LV_STATE_PRESSED);
            lv_obj_add_event_cb(b, palette_cb, LV_EVENT_CLICKED, (void *)(intptr_t)k);
        }
        break;
    }
    case PANE_GROUP: {                                              // every non-button field of the group, from the schema
        size_t n = 0, ng = 0;
        const station_schema_t *sc = station_schema(&n);
        const station_group_t *g = station_groups(&ng);
        for (size_t k = 0; k < n; k++) {
            if (sc[k].per_button || fr->index >= (int)ng || strcmp(sc[k].group, g[fr->index].id)) continue;
            if ((sc[k].field == STATION_FIELD_SYSLOG_HOST || sc[k].field == STATION_FIELD_SYSLOG_PORT) &&
                edit.syslog_to != STATION_SYSLOG_ADDRESS) continue;     // only an Address needs them
            if (sc[k].kind == STATION_KIND_DB) { item_kv(sc[k].label, sidetone_name(edit.sidetone_db), field_cb, sc[k].field); continue; }
            if (sc[k].kind == STATION_KIND_CHOICE) { item_kv(sc[k].label, choice_name(sc[k].field, 0), field_cb, sc[k].field); continue; }
            if (sc[k].kind == STATION_KIND_TOKENS) { item_kv(sc[k].label, tokens_text(edit.access_tokens), field_cb, sc[k].field); continue; }
            if (sc[k].kind == STATION_KIND_SLIDER) {
                field_get(&edit, sc[k].field, 0, v, sizeof v);
                item_kv(sc[k].label, with_unit(&sc[k], atoi(v)), field_cb, sc[k].field);
                continue;
            }
            if (sc[k].field == STATION_FIELD_HOST) { item_kv(sc[k].label, server_text(), field_cb, sc[k].field); continue; }
            field_get(&edit, sc[k].field, 0, v, sizeof v);
            item_kv(sc[k].label, v, field_cb, sc[k].field);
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
    case PANE_CHOICE: {
        const station_schema_t *sc = station_schema_find((station_field_t)fr->field);
        char v[8];
        field_get(&edit, fr->field, fr->index, v, sizeof v);
        for (int k = 0; sc && k < sc->n_choices; k++) {
            char text[48];
            snprintf(text, sizeof text, "%s%s", sc->choices[k], k == atoi(v) ? "   (current)" : "");
            item(text, choice_cb, k);
        }
        break;
    }
    case PANE_SERVER:
        for (int k = 0; k < s->server_count; k++) {                 // name on the left; address and users at the right
            char text[48], right[40];
            snprintf(text, sizeof text, "%s%s", s->servers[k].name[0] ? s->servers[k].name : "(unnamed)",
                     edit.cert_fp[0] && !strcasecmp(s->servers[k].cert_fp, edit.cert_fp) ? "   (pinned)" : "");
            snprintf(right, sizeof right, "%s\n%u/%u users", s->servers[k].host, s->servers[k].users, s->servers[k].max_users);
            lv_obj_t *b = item(text, server_cb, k);
            lv_obj_t *r = ui_label(b, right, ui_font_small, lv_color_hex(UI_COLOR_LIGHT));
            lv_obj_set_style_text_align(r, LV_TEXT_ALIGN_RIGHT, 0);
        }
        item(s->server_scanning ? "Searching..." : s->server_count ? "Scan again" : "Scan", server_cb, SERVER_SCAN);
        item("Custom address", server_cb, SERVER_CUSTOM);
        item("Find automatically", server_cb, SERVER_AUTO);
        break;
    case PANE_SLIDER: {
        const station_schema_t *sc = station_schema_find((station_field_t)fr->field);
        if (!sc) break;
        lv_obj_t *wrap = ui_plain(list);
        lv_obj_set_size(wrap, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(wrap, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(wrap, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_hor(wrap, 22, 0);
        lv_obj_set_style_pad_top(wrap, 14, 0);
        lv_obj_set_style_pad_row(wrap, 12, 0);
        slider_obj = lv_slider_create(wrap);
        lv_obj_set_size(slider_obj, LV_PCT(100), 10);
        lv_slider_set_range(slider_obj, sc->min, sc->max);
        lv_slider_set_value(slider_obj, slider_val, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(slider_obj, lv_color_hex(UI_COLOR_ROW_PRESSED), LV_PART_MAIN);   // the track: visible on the list
        lv_obj_set_style_bg_opa(slider_obj, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(slider_obj, lv_color_hex(UI_COLOR_LIGHT), LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(slider_obj, lv_color_hex(UI_COLOR_LIGHT), LV_PART_KNOB);
        lv_obj_set_style_pad_all(slider_obj, 7, LV_PART_KNOB);
        lv_obj_set_ext_click_area(slider_obj, 14);          // a thin bar under a finger
        lv_obj_add_event_cb(slider_obj, slider_cb, LV_EVENT_VALUE_CHANGED, NULL);
        lv_obj_t *row = ui_plain(wrap);
        lv_obj_set_size(row, LV_PCT(100), 34);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        static const struct { const char *t; int dir; } steps[] = { { "-", -1 }, { "+", 1 } };
        for (int k = 0; k < 2; k++) {
            lv_obj_t *b = ui_button(row, steps[k].t, lv_color_hex(UI_COLOR_LIGHT), lv_color_black());
            lv_obj_set_size(b, 84, 32);
            lv_obj_add_event_cb(b, step_cb, LV_EVENT_CLICKED, (void *)(intptr_t)steps[k].dir);
        }
        break;
    }
    case PANE_TOKENS: {
        int n = station_tokens_count(edit.access_tokens);
        if (n < STATION_TOKENS_MAX) item("Add", tokens_cb, TOKEN_ADD);    // full: the server keeps no more
        if (n > 0) item("Delete", tokens_cb, TOKEN_DELETE);
        break;
    }
    case PANE_TOKEN_DELETE:
        for (int k = 0; station_tokens_get(edit.access_tokens, k, v, sizeof v); k++) item(v, token_delete_cb, k);
        break;
    case PANE_SIDETONE:
        for (int k = 0; k < STATION_DB_PRESETS; k++) {
            char text[32];
            snprintf(text, sizeof text, "%s%s", station_db_presets[k].name,
                     station_db_presets[k].db == edit.sidetone_db ? "   (current)" : "");
            item(text, sidetone_cb, k);
        }
        break;
    }
}

// What a new access token may hold: printable ASCII but the comma that separates them.
static const char *token_chars(void)
{
    static char buf[96];
    if (!buf[0]) { int n = 0; for (char c = ' '; c <= '~'; c++) if (c != ',') buf[n++] = c; buf[n] = 0; }
    return buf;
}

static void render_keyboard(void)
{
    frame_t *fr = top();
    const station_schema_t *sc = station_schema_find((station_field_t)fr->field);
    bool token = fr->field == STATION_FIELD_ACCESS_TOKENS;
    char v[STATION_STR_MAX];
    if (token) v[0] = 0;                                 // a new code, not the list
    else field_get(&edit, fr->field, fr->index, v, sizeof v);
    lv_textarea_set_max_length(ta, token ? STATION_TOKEN_LEN : field_numeric(fr->field) ? 11 : sc && sc->max_len ? sc->max_len : STATION_STR_MAX - 1);
    lv_textarea_set_text(ta, v);
    lv_textarea_set_accepted_chars(ta, field_numeric(fr->field) ? "0123456789-" : token ? token_chars() : NULL);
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
    case PANE_GROUP: {
        size_t ng = 0;
        const station_group_t *g = station_groups(&ng);
        const char *t = fr->index < (int)ng ? g[fr->index].title : "";
        const char *cut = strstr(t, " configuration");
        snprintf(buf, sizeof buf, "%.*s", cut ? (int)(cut - t) : (int)strlen(t), t);
        return buf;
    }
    case PANE_KEYBOARD: return fr->field == STATION_FIELD_ACCESS_TOKENS ? "New token" : field_name(fr->field);
    case PANE_SIDETONE: return "Sidetone";
    case PANE_CHOICE:
    case PANE_SLIDER: { const station_schema_t *sc = station_schema_find((station_field_t)fr->field); return sc ? sc->label : ""; }
    case PANE_CHANNEL_LIST: return "Channel";
    case PANE_TOKENS: return "Access tokens";
    case PANE_TOKEN_DELETE: return "Delete a token";
    case PANE_SERVER: return "Server";
    }
    return "";
}

static void render(void)
{
    frame_t *fr = top();
    lv_label_set_text(title_lbl, pane_title(fr));
    bool keyboard = fr->pane == PANE_KEYBOARD;
    bool saveable = keyboard || fr->pane == PANE_WIFI || fr->pane == PANE_CHANNEL || fr->pane == PANE_GROUP || fr->pane == PANE_SERVER ||
                    fr->pane == PANE_SLIDER || fr->pane == PANE_TOKENS;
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
    lv_obj_set_ext_click_area(back_btn, 8);          // the whole corner of the bar, and a little below it
    lv_obj_align(back_btn, LV_ALIGN_LEFT_MID, 4, 0);
    lv_obj_add_event_cb(back_btn, on_back, LV_EVENT_CLICKED, NULL);
    save_btn = ui_button(topbar, "Save", lv_color_hex(UI_COLOR_LIGHT), lv_color_black());
    lv_obj_set_size(save_btn, 64, UI_TOPBAR_H - 8);
    lv_obj_set_ext_click_area(save_btn, 8);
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
    const station_snapshot_t *s = ui_snapshot();
    edit = s->config;
    depth = 1;
    stack[0] = (frame_t){ PANE_ROOT, 0, 0 };
    // Several servers answered and none is pinned: the station waits for a choice, so open at it
    // (Back still leads up through Audio configuration to the root).
    size_t ng = 0;
    const station_group_t *g = station_groups(&ng);
    if (s->state == STATION_STATE_UNCONFIGURED && s->config.wifi_ssid[0] && !s->config.host[0] && s->server_count > 1)
        for (size_t k = 0; k < ng; k++)
            if (!strcmp(g[k].id, "audio")) { stack[depth++] = (frame_t){ PANE_GROUP, (int)k, 0 }; stack[depth++] = (frame_t){ PANE_SERVER, 0, 0 }; }
    render();
}

void ui_config_update(const station_evt_t *ev)
{
    if (depth == 0) return;
    frame_t *fr = top();
    if (fr->pane == PANE_KEYBOARD) return;
    if (ev->kind == STATION_EVT_SCAN_RESULT && fr->pane == PANE_WIFI_SCAN) { render_info(); render_list(); return; }
    if (ev->kind == STATION_EVT_CHANNEL_LIST && fr->pane == PANE_CHANNEL_LIST) { render_info(); render_list(); return; }
    if (ev->kind == STATION_EVT_SERVER_LIST && fr->pane == PANE_SERVER) { render_info(); render_list(); return; }
    if (ev->kind == STATION_EVT_STATUS && fr->pane != PANE_ROOT) return;           // only the root pane shows memory
    render_info();
}

void ui_config_debug_goto(int pane, int index)
{
    int field = 0;
    if (pane == PANE_KEYBOARD || pane == PANE_CHOICE || pane == PANE_SLIDER) field = index, index = 0;
    if (pane == PANE_SLIDER) { char v[16]; field_get(&edit, field, 0, v, sizeof v); slider_val = atoi(v); }
    push(pane, index, field);
}
