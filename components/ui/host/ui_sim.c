// Host simulator: the real UI on an SDL window, driven by a fake station so
// every screen and transition can be exercised on the Mac. With --shots it
// runs a scripted tour headlessly and writes a BMP of each screen
// (`make ui-shots`), which is how the screens are reviewed without hardware.
//
// Interactive hotkeys:  c  two-finger swipe   d  drop the server   x  deny the next join

#include "ui/ui_core.h"
#include "ui_internal.h"
#include "contracts/station_config.h"
#include "lvgl/lvgl.h"
#include <SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "splash_logo.h"

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

// ---------------------------------------------------------------- fake station

typedef struct {
    station_snapshot_t snap;
    station_config_t   staged;
    bool     splash_done, deny_next, held[STATION_BUTTONS], grown[STATION_BUTTONS];
    uint32_t t_next;                 // when the next state transition fires
    int      pending_join;           // button being joined, -1 none
    uint32_t t_join, t_scan, t_servers;
    int      downs;                  // BUTTON_DOWNs received: a volume drag must add none
} fake_t;
static fake_t fs;

static void emit(station_evt_kind_t kind, int32_t arg)
{
    station_evt_t ev = { .kind = kind, .state = fs.snap.state, .arg = arg };
    ui_apply(&ev, &fs.snap);
}

static void set_state(station_state_t s)
{
    fs.snap.state = s;
    emit(STATION_EVT_STATE_CHANGED, 0);
}

static void fs_decide_after_splash(uint32_t now)
{
    if (!fs.snap.config.wifi_ssid[0]) { set_state(STATION_STATE_UNCONFIGURED); emit(STATION_EVT_OPEN_CONFIG, 0); return; }
    if (fs.snap.state == STATION_STATE_WIFI_FAILED) { emit(STATION_EVT_OPEN_CONFIG, 0); return; }
}

static void fs_start_connecting(uint32_t now)
{
    set_state(STATION_STATE_WIFI_CONNECTING);
    fs.t_next = now + 1200;
}

static void fs_send(void *ctx, const station_cmd_t *c)
{
    (void)ctx;
    uint32_t now = now_ms();
    switch (c->kind) {
    case STATION_CMD_SPLASH_DONE:
        fs.splash_done = true;
        fs_decide_after_splash(now);
        break;
    case STATION_CMD_BUTTON_DOWN:
        fs.downs++;
        fs.held[c->index] = true;
        if (fs.snap.joined == c->index) { fs.snap.transmitting = true; emit(STATION_EVT_TRANSMITTING, 1); break; }
        if (!fs.snap.button_available[c->index]) break;
        fs.pending_join = c->index; fs.t_join = now + 300;
        memset(fs.grown, 0, sizeof fs.grown);
        emit(STATION_EVT_JOINING, c->index);
        break;
    case STATION_CMD_BUTTON_UP:
        fs.held[c->index] = false;
        if (fs.snap.transmitting) { fs.snap.transmitting = false; emit(STATION_EVT_TRANSMITTING, 0); }
        break;
    case STATION_CMD_GROW_DONE:
        fs.grown[c->index] = true;
        if (fs.snap.joined == c->index && fs.held[c->index] && !fs.snap.transmitting) {
            fs.snap.transmitting = true; emit(STATION_EVT_TRANSMITTING, 1);
        }
        break;
    case STATION_CMD_SET_FIELD:
        station_config_set_field(&fs.staged, c->field, c->index, c->str, c->arg);
        break;
    case STATION_CMD_SAVE_CONFIG: {
        bool wifi_changed = strcmp(fs.staged.wifi_ssid, fs.snap.config.wifi_ssid) || strcmp(fs.staged.wifi_psk, fs.snap.config.wifi_psk);
        fs.snap.config = fs.staged;
        emit(STATION_EVT_CONFIG_CHANGED, 0);
        if (wifi_changed && fs.snap.config.wifi_ssid[0]) fs_start_connecting(now);
        break;
    }
    case STATION_CMD_DISCARD_CONFIG:
        fs.staged = fs.snap.config;
        break;
    case STATION_CMD_WIFI_SCAN:
        fs.snap.scan_count = 0;
        fs.t_scan = now + 800;
        break;
    case STATION_CMD_SERVER_SCAN:                   // the real one blocks the station ~1.5 s
        fs.snap.server_scanning = true;
        emit(STATION_EVT_SERVER_LIST, fs.snap.server_count);
        fs.t_servers = now + 300;
        break;
    case STATION_CMD_RECONNECT:
        fs_start_connecting(now);
        break;
    case STATION_CMD_SET_VOLUME:
        fs.snap.volume = (uint8_t)c->arg;
        break;
    case STATION_CMD_UPDATE_MODE:                   // the device restarts; here the boot flow just runs again
        fs.snap.update_mode = c->arg != 0;
        fs.snap.joined = -1; fs.snap.transmitting = false; fs.snap.wifi_connected = false; fs.snap.ip[0] = 0; fs.snap.reason[0] = 0;
        memset(fs.snap.button_available, 0, sizeof fs.snap.button_available);
        set_state(STATION_STATE_BOOT);
        fs_start_connecting(now);
        break;
    }
}

static void fs_servers(void);

static void fs_tick(uint32_t now)
{
    if (fs.t_next && (int32_t)(now - fs.t_next) >= 0) {
        fs.t_next = 0;
        switch (fs.snap.state) {
        case STATION_STATE_WIFI_CONNECTING:
            fs.snap.wifi_connected = true; snprintf(fs.snap.ip, sizeof fs.snap.ip, "192.168.1.57"); fs.snap.reason[0] = 0;
            if (fs.snap.update_mode) { snprintf(fs.snap.reason, sizeof fs.snap.reason, "http://%s/", fs.snap.ip); set_state(STATION_STATE_UPDATE); break; }
            set_state(STATION_STATE_CONNECTING); fs.t_next = now + 900; break;
        case STATION_STATE_CONNECTING:
            for (int i = 0; i < STATION_BUTTONS; i++) fs.snap.button_available[i] = true;
            fs.snap.joined = 0;
            { static const char *paths[] = { "/", "Lobby", "Lobby/Red", "Lobby/Blue", "Lobby/Green", "Lobby/Purple" };
              fs.snap.channel_count = 6;
              for (int i = 0; i < 6; i++) snprintf(fs.snap.channels[i].path, sizeof fs.snap.channels[i].path, "%s", paths[i]); }
            fs.snap.max_bandwidth = 40000; fs.snap.effective_bitrate = 20400;     // a limited server
            set_state(STATION_STATE_READY);
            emit(STATION_EVT_CHANNEL_LIST, 5); break;
        case STATION_STATE_BACKOFF:
            fs_start_connecting(now); break;
        default: break;
        }
    }
    if (fs.pending_join >= 0 && (int32_t)(now - fs.t_join) >= 0) {
        int b = fs.pending_join; fs.pending_join = -1;
        if (fs.deny_next) { fs.deny_next = false; emit(STATION_EVT_JOIN_DENIED, b); }
        else {
            fs.snap.joined = (int8_t)b;
            emit(STATION_EVT_JOINED, b);
            if (fs.held[b] && fs.grown[b]) { fs.snap.transmitting = true; emit(STATION_EVT_TRANSMITTING, 1); }
        }
    }
    if (fs.t_scan && (int32_t)(now - fs.t_scan) >= 0) {
        fs.t_scan = 0;
        static const char *names[] = { "Clubhouse", "NTRAK-Layout", "xfinitywifi", "Guest", "Workshop-5G" };
        static const bool sec[] = { true, true, false, false, true };
        fs.snap.scan_count = 5;
        for (int i = 0; i < 5; i++) { snprintf(fs.snap.scan[i].ssid, 33, "%s", names[i]); fs.snap.scan[i].secure = sec[i]; fs.snap.scan[i].rssi = (int8_t)(-40 - 8 * i); }
        emit(STATION_EVT_SCAN_RESULT, 0);
    }
    if (fs.t_servers && (int32_t)(now - fs.t_servers) >= 0) {
        fs.t_servers = 0;
        fs_servers();
        fs.snap.server_scanning = false;
        emit(STATION_EVT_SERVER_LIST, fs.snap.server_count);
    }
}

// Three servers answer discovery: one with the stations, a second club's, and a bench.
static void fs_servers(void)
{
    static const char *names[] = { "Clubhouse", "NTRAK layout", "Test bench" }, *hosts[] = { "192.168.1.20", "192.168.1.1", "192.168.1.77" };
    static const uint16_t users[] = { 3, 5, 0 }, max[] = { 20, 20, 8 };
    fs.snap.server_count = 3;
    for (int i = 0; i < 3; i++) {
        station_server_t *e = &fs.snap.servers[i];
        snprintf(e->name, sizeof e->name, "%s", names[i]);
        snprintf(e->host, sizeof e->host, "%s", hosts[i]);
        for (int k = 0; k < 64; k++) e->cert_fp[k] = "0123456789abcdef"[(k * 7 + i * 5 + 3) & 15];
        e->cert_fp[64] = 0;
        e->port = 64738; e->users = users[i]; e->max_users = max[i];
    }
}

static void fs_drop_server(uint32_t now)
{
    fs.snap.joined = -1; fs.snap.transmitting = false;
    snprintf(fs.snap.reason, sizeof fs.snap.reason, "server unreachable");
    set_state(STATION_STATE_BACKOFF);
    fs.t_next = now + 3000;
}

static void fs_init(bool configured)
{
    memset(&fs, 0, sizeof fs);
    fs.pending_join = -1;
    fs.snap.joined = -1;
    station_config_t *c = &fs.snap.config;
    snprintf(c->name, sizeof c->name, "Yard tower");
    snprintf(c->host, sizeof c->host, "192.168.1.1");
    c->port = 64738; c->bitrate = 32000; c->sidetone_db = -12; c->initial_volume = STATION_VOLUME_BOOT; c->led_brightness = 100; c->echo_cancel = 1;
    fs.snap.volume = c->initial_volume;
    snprintf(c->ntp_server, sizeof c->ntp_server, "pool.ntp.org"); snprintf(c->timezone, sizeof c->timezone, "EST5EDT,M3.2.0,M11.1.0");
    snprintf(c->syslog_host, sizeof c->syslog_host, "192.168.8.1"); c->syslog_port = 514; c->syslog_to = STATION_SYSLOG_ADDRESS;
    c->gate_level_dbfs = STATION_GATE_LEVEL_DEFAULT; c->gate_attack_ms = STATION_GATE_ATTACK_DEFAULT;
    c->gate_hold_ms = STATION_GATE_HOLD_DEFAULT; c->gate_release_ms = STATION_GATE_RELEASE_DEFAULT;
    const char *labels[] = { "Dispatch", "Yard", "Mainline East", "Helpers" };
    const char *chans[] = { "Lobby", "Red", "Blue", "Nonexistent" };
    for (int i = 0; i < STATION_BUTTONS; i++) {
        snprintf(c->buttons[i].label, 16, "%s", labels[i]);
        snprintf(c->buttons[i].channel, sizeof c->buttons[i].channel, "%s", chans[i]);
        c->buttons[i].color = (uint8_t)(i * 2);
    }
    if (configured) { snprintf(c->wifi_ssid, 33, "NTRAK-Layout"); snprintf(c->wifi_psk, 64, "rails"); }
    fs.snap.mem_internal_free = 203 * 1024; fs.snap.mem_psram_free = 7900 * 1024;   // plausible device figures
    snprintf(fs.snap.version, sizeof fs.snap.version, "v0.4-sim");
    fs.staged = *c;
}

// ---------------------------------------------------------------- hotkeys (via LVGL's keypad device)

static void hotkey_cb(lv_event_t *e)
{
    uint32_t key = lv_event_get_key(e);
    uint32_t now = now_ms();
    if (ui_key(key)) return;                        // a text field is open: the key is typing, not a hotkey
    if (key == 'c') ui_two_finger_swipe();
    else if (key == 'd') fs_drop_server(now);
    else if (key == 'x') { fs.deny_next = true; printf("next join will be denied\n"); }
}

// ---------------------------------------------------------------- screenshots

static const char *shot_dir;
static int shot_n;
static size_t lv_peak_used;      // LVGL heap in use, max over the tour, measured before each snapshot

static void note_lv_heap(void)
{
    lv_mem_monitor_t m;
    lv_mem_monitor(&m);
    size_t used = m.total_size - m.free_size;
    if (used > lv_peak_used) lv_peak_used = used;
}

static void shot(const char *name)
{
    if (!shot_dir) return;
    lv_refr_now(NULL);
    note_lv_heap();
    lv_draw_buf_t *b = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_XRGB8888);
    if (!b) { fprintf(stderr, "snapshot failed: %s\n", name); return; }
    char path[256];
    snprintf(path, sizeof path, "%s/%02d-%s.bmp", shot_dir, ++shot_n, name);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); lv_draw_buf_destroy(b); return; }
    uint32_t w = b->header.w, h = b->header.h, row = ((w * 3 + 3) / 4) * 4, size = 54 + row * h;
    uint8_t hdr[54] = { 'B', 'M', size, size >> 8, size >> 16, size >> 24, 0, 0, 0, 0, 54, 0, 0, 0,
                        40, 0, 0, 0, w, w >> 8, w >> 16, w >> 24, h, h >> 8, h >> 16, h >> 24, 1, 0, 24, 0 };
    fwrite(hdr, 1, 54, f);
    uint8_t *line = calloc(row, 1);
    for (int y = (int)h - 1; y >= 0; y--) {
        const uint8_t *src = b->data + (size_t)y * b->header.stride;
        for (uint32_t x = 0; x < w; x++) { line[x * 3] = src[x * 4]; line[x * 3 + 1] = src[x * 4 + 1]; line[x * 3 + 2] = src[x * 4 + 2]; }
        fwrite(line, 1, row, f);
    }
    free(line);
    fclose(f);
    lv_draw_buf_destroy(b);
    printf("shot %s\n", path);
}

// The scripted tour. Each step runs when its time arrives; times are relative
// to start and spaced so animations and the fake station's timers settle.
typedef struct { uint32_t at; void (*fn)(void); } step_t;
static void s_splash_early(void) { shot("splash-wipe-early"); }
static void s_splash_mid(void)   { shot("splash-wipe-mid"); }
// A press on the logo itself, mid-wipe, through LVGL's real input path (an SDL mouse event).
static void sdl_mouse(Uint32 type, int x, int y)
{
    SDL_Event ev = { 0 };
    ev.type = type; ev.button.button = SDL_BUTTON_LEFT; ev.button.x = x; ev.button.y = y;
    ev.button.windowID = 1;                                  // LVGL's mouse driver matches the window id; the sim has one window
    if (type == SDL_MOUSEMOTION) { ev.motion.x = x; ev.motion.y = y; ev.motion.windowID = 1; }
    SDL_PushEvent(&ev);
}
static void s_splash_tap(void)   { sdl_mouse(SDL_MOUSEMOTION, 160, 110); sdl_mouse(SDL_MOUSEBUTTONDOWN, 160, 110); }
static void s_splash_tapped(void) { sdl_mouse(SDL_MOUSEBUTTONUP, 160, 110); shot("config-from-splash-logo-tap"); }
// Volume drags on the PTT screen, through LVGL's real input path. Each starts on a button;
// none may press it (fs.downs is checked after each).
static int downs_before;
static void vol_check(const char *name, int want)
{
    shot(name);
    printf("%s: volume %d (want %d), button presses during the drag: %d\n", name, fs.snap.volume, want, fs.downs - downs_before);
}
static void v1_down(void) { downs_before = fs.downs; sdl_mouse(SDL_MOUSEMOTION, 100, 60); sdl_mouse(SDL_MOUSEBUTTONDOWN, 100, 60); }
static void v1_m1(void)   { sdl_mouse(SDL_MOUSEMOTION, 100, 100); }
static void v1_m2(void)   { sdl_mouse(SDL_MOUSEMOTION, 100, 170); }
static void v1_up(void)   { sdl_mouse(SDL_MOUSEBUTTONUP, 100, 170); }
static void v1_shot(void) { vol_check("ptt-volume-low", 20); }
static void v2_down(void) { downs_before = fs.downs; sdl_mouse(SDL_MOUSEMOTION, 200, 80); sdl_mouse(SDL_MOUSEBUTTONDOWN, 200, 80); }
static void v2_m1(void)   { sdl_mouse(SDL_MOUSEMOTION, 200, 140); }
static void v2_m2(void)   { sdl_mouse(SDL_MOUSEMOTION, 200, 200); }
static void v2_up(void)   { sdl_mouse(SDL_MOUSEBUTTONUP, 200, 200); }
static void v2_shot(void) { vol_check("ptt-volume-muted", 0); }
static void v3_down(void) { downs_before = fs.downs; sdl_mouse(SDL_MOUSEMOTION, 305, 220); sdl_mouse(SDL_MOUSEBUTTONDOWN, 305, 220); }   /* on the strip */
static void v3_m1(void)   { sdl_mouse(SDL_MOUSEMOTION, 305, 160); }
static void v3_m2(void)   { sdl_mouse(SDL_MOUSEMOTION, 305, 50); }
static void v3_up(void)   { sdl_mouse(SDL_MOUSEBUTTONUP, 305, 50); }
static void v3_shot(void) { vol_check("ptt-volume-high", 85); }
static void v4_down(void) { downs_before = fs.downs; sdl_mouse(SDL_MOUSEMOTION, 220, 100); sdl_mouse(SDL_MOUSEBUTTONDOWN, 220, 100); }
static void v4_m1(void)   { sdl_mouse(SDL_MOUSEMOTION, 220, 135); }
static void v4_m2(void)   { sdl_mouse(SDL_MOUSEMOTION, 220, 170); }
static void v4_up(void)   { sdl_mouse(SDL_MOUSEBUTTONUP, 220, 170); }
static void v4_shot(void) { vol_check("ptt-volume-mid", 50); }
// A still press on a button is still a press, after the decision time.
static void p_down(void)  { downs_before = fs.downs; sdl_mouse(SDL_MOUSEMOTION, 100, 60); sdl_mouse(SDL_MOUSEBUTTONDOWN, 100, 60); }
static void p_up(void)    { sdl_mouse(SDL_MOUSEBUTTONUP, 100, 60); printf("still press: button presses %d (want 1)\n", fs.downs - downs_before); }
static void s_config_root(void)  { shot("config-root"); }
static void s_wifi(void)         { ui_config_debug_goto(1, 0); shot("config-wifi"); }
// A wrong password, as the device glue would report it: the reason shows on both panes, then put things back.
static void s_wifi_failed(void)
{
    fs.snap.state = STATION_STATE_WIFI_FAILED; snprintf(fs.snap.reason, sizeof fs.snap.reason, "wrong password");
    ui_debug_close_config(); ui_open_config(); shot("config-root-wifi-failed");
    ui_config_debug_goto(1, 0); shot("config-wifi-failed");
    fs.snap.state = STATION_STATE_UNCONFIGURED; fs.snap.reason[0] = 0;
    ui_debug_close_config(); ui_open_config(); ui_config_debug_goto(1, 0);
}
static void s_scan(void)         { station_cmd_t c = { .kind = STATION_CMD_WIFI_SCAN }; fs_send(NULL, &c); ui_config_debug_goto(2, 0); }
static void s_scan_shot(void)    { shot("config-wifi-scan"); }
static void s_keyboard(void)     { ui_config_debug_goto(7, STATION_FIELD_WIFI_PSK); shot("config-keyboard"); }
static void s_typed(void)        { for (const char *c = "rails!"; *c; c++) ui_key((uint8_t)*c); ui_key(LV_KEY_BACKSPACE); shot("config-keyboard-typed"); ui_key(LV_KEY_ENTER); }
static void s_channels(void)     { ui_debug_close_config(); ui_open_config(); ui_config_debug_goto(3, 0); shot("config-channels"); }
static void s_channel(void)      { ui_config_debug_goto(4, 2); shot("config-channel"); }
static void s_palette(void)      { ui_config_debug_goto(5, 2); shot("config-palette"); }
static void s_audio(void)        { ui_debug_close_config(); ui_open_config(); ui_config_debug_goto(6, 2); shot("config-audio"); }
static void s_sidetone(void)     { ui_config_debug_goto(8, 0); shot("config-sidetone"); }
static void s_pttmode(void)      { ui_debug_close_config(); ui_open_config(); ui_config_debug_goto(6, 2); ui_config_debug_goto(10, STATION_FIELD_PTT_MODE); shot("config-ptt-mode"); }
static void s_server_addr(void)  { ui_debug_close_config(); ui_open_config(); ui_config_debug_goto(6, 2); ui_config_debug_goto(11, 0); shot("config-server-address"); }
static void s_system(void)       { ui_debug_close_config(); ui_open_config(); ui_config_debug_goto(6, 4); shot("config-system"); }
static void s_configure(void)    { snprintf(fs.staged.wifi_ssid, 33, "NTRAK-Layout"); station_cmd_t c = { .kind = STATION_CMD_SAVE_CONFIG }; fs_send(NULL, &c); ui_debug_close_config(); shot("splash-connecting"); }
static void s_ptt_idle(void)     { shot("ptt-idle"); }
static void s_press1(void)       { station_cmd_t c = { .kind = STATION_CMD_BUTTON_DOWN, .index = 1 }; fs_send(NULL, &c); }
static void s_growing(void)      { shot("ptt-growing"); }
static void s_transmitting(void) { shot("ptt-joined-transmitting"); station_cmd_t c = { .kind = STATION_CMD_BUTTON_UP, .index = 1 }; fs_send(NULL, &c); }
static void s_joined_idle(void)  { shot("ptt-joined-idle"); }
static void s_press2(void)       { station_cmd_t c = { .kind = STATION_CMD_BUTTON_DOWN, .index = 2 }; fs_send(NULL, &c); }
static void s_switching(void)    { shot("ptt-switch-rows-growing"); }
static void s_switched(void)     { shot("ptt-switch-rows-transmitting"); station_cmd_t u = { .kind = STATION_CMD_BUTTON_UP, .index = 2 }; fs_send(NULL, &u); }
static void s_audio_limited(void) { ui_open_config(); ui_config_debug_goto(6, 2); shot("config-audio-limited"); ui_debug_close_config(); }
static void s_chanlist(void)     { ui_open_config(); ui_config_debug_goto(3, 0); ui_config_debug_goto(4, 2); ui_config_debug_goto(9, 2); shot("config-channel-list"); ui_debug_close_config(); }
static void s_deny(void)         { fs.deny_next = true; station_cmd_t c = { .kind = STATION_CMD_BUTTON_DOWN, .index = 3 }; fs_send(NULL, &c); station_cmd_t u = { .kind = STATION_CMD_BUTTON_UP, .index = 3 }; fs_send(NULL, &u); }
static void s_denied(void)       { shot("ptt-denied"); fs_drop_server(now_ms()); }
static void s_reconnecting(void) { shot("splash-reconnecting"); }
// Remote configuration: Enable remote configuration on the root pane "restarts" the fake station; the splash shows the page's URL.
static void s_update_on(void)    { ui_open_config(); shot("config-root-ready"); station_cmd_t c = { .kind = STATION_CMD_UPDATE_MODE, .arg = 1 }; fs_send(NULL, &c); ui_debug_close_config(); }
static void s_update_splash(void) { shot("splash-update"); }
static void s_update_root(void)  { ui_open_config(); shot("config-root-update"); ui_debug_close_config(); }
// No address, three servers answer, none pinned: the station connects to none and the
// configuration opens at the choice. A pick (a real tap on the second row), a rescan, then Save.
static void s_choose(void)
{
    ui_debug_close_config();
    fs.snap.update_mode = false;
    fs.snap.config.host[0] = 0; fs.snap.config.cert_fp[0] = 0; fs.staged = fs.snap.config;
    fs.snap.wifi_connected = true;
    fs_servers();
    snprintf(fs.snap.reason, sizeof fs.snap.reason, "3 servers found - choose one");
    set_state(STATION_STATE_UNCONFIGURED);
    shot("splash-choose-server");
}
static void s_choose_open(void)  { emit(STATION_EVT_OPEN_CONFIG, 0); shot("config-server-choose"); }
static void s_pick_down(void)    { sdl_mouse(SDL_MOUSEMOTION, 120, 216); sdl_mouse(SDL_MOUSEBUTTONDOWN, 120, 216); }
static void s_pick_up(void)      { sdl_mouse(SDL_MOUSEBUTTONUP, 120, 216); }
static void s_row_pressed(void)  { shot("config-row-pressed"); }
static void s_picked(void)       { shot("config-server-picked"); }
static void s_rescan(void)       { station_cmd_t c = { .kind = STATION_CMD_SERVER_SCAN }; fs_send(NULL, &c); shot("config-server-searching"); }
static void s_rescanned(void)    { shot("config-server-list"); }
static void s_save_down(void)    { sdl_mouse(SDL_MOUSEMOTION, 288, 18); sdl_mouse(SDL_MOUSEBUTTONDOWN, 288, 18); }
static void s_save_up(void)      { sdl_mouse(SDL_MOUSEBUTTONUP, 288, 18); }
static void s_save_pressed(void) { shot("config-save-pressed"); }
static void s_saved(void)        { shot("config-audio-server-pinned"); }
static void s_back_down(void)    { sdl_mouse(SDL_MOUSEMOTION, 36, 18); sdl_mouse(SDL_MOUSEBUTTONDOWN, 36, 18); }
static void s_back_pressed(void) { shot("config-back-pressed"); }
static void s_back_up(void)      { sdl_mouse(SDL_MOUSEBUTTONUP, 36, 18); }
static void s_back_done(void)    { shot("config-after-back"); }
// Syslog to the server: the choice, picked with a real tap, then the System pane without the
// address fields and naming where the lines go.
static void s_syslog_choice(void) { ui_debug_close_config(); snprintf(fs.snap.server_addr, sizeof fs.snap.server_addr, "192.168.1.1");
                                    ui_open_config(); ui_config_debug_goto(6, 4); ui_config_debug_goto(10, STATION_FIELD_SYSLOG_TO); shot("config-syslog-to"); }
static void s_syslog_down(void)   { sdl_mouse(SDL_MOUSEMOTION, 120, 216); sdl_mouse(SDL_MOUSEBUTTONDOWN, 120, 216); }
static void s_syslog_up(void)     { sdl_mouse(SDL_MOUSEBUTTONUP, 120, 216); }
static void s_syslog_shot(void)   { shot("config-system-syslog-server"); }
// The mic gate: its group (the fifth on the root list), a slider pane, a step and a drag on the slider.
static void s_gate(void)        { ui_debug_close_config(); ui_open_config(); ui_config_debug_goto(6, 3); shot("config-gate"); }
static void s_gate_hold(void)   { ui_config_debug_goto(12, STATION_FIELD_GATE_HOLD); shot("config-gate-hold"); }
static void s_gate_plus(void)   { sdl_mouse(SDL_MOUSEMOTION, 270, 214); sdl_mouse(SDL_MOUSEBUTTONDOWN, 270, 214); }
static void s_gate_plus_up(void){ sdl_mouse(SDL_MOUSEBUTTONUP, 270, 214); }
static void s_gate_drag0(void)  { sdl_mouse(SDL_MOUSEMOTION, 60, 167); sdl_mouse(SDL_MOUSEBUTTONDOWN, 60, 167); }
static void s_gate_drag1(void)  { sdl_mouse(SDL_MOUSEMOTION, 200, 167); }
static void s_gate_drag2(void)  { sdl_mouse(SDL_MOUSEBUTTONUP, 200, 167); }
static void s_gate_moved(void)  { shot("config-gate-hold-moved"); }
static void s_gate_saved(void)  { sdl_mouse(SDL_MOUSEMOTION, 288, 18); sdl_mouse(SDL_MOUSEBUTTONDOWN, 288, 18); }
static void s_gate_saved_up(void) { sdl_mouse(SDL_MOUSEBUTTONUP, 288, 18); }
static void s_gate_after(void)  { shot("config-gate-staged"); }
// Access tokens: the empty pane from the Audio group, a new one typed, two more, the delete list,
// one deleted, then Save back to the Audio group with its row scrolled into view.
static void type_token(const char *s) { ui_config_debug_goto(7, STATION_FIELD_ACCESS_TOKENS); for (; *s; s++) ui_key((uint8_t)*s); }
static void s_tok_empty(void)  { ui_debug_close_config(); ui_open_config(); ui_config_debug_goto(6, 2); ui_config_debug_goto(13, 0); shot("config-tokens-empty"); }
static void s_tok_typed(void)  { type_token("yard,4"); shot("config-token-new"); ui_key(LV_KEY_ENTER); }   // the comma is refused
static void s_tok_more(void)   { type_token("east end"); ui_key(LV_KEY_ENTER); type_token("helpers"); ui_key(LV_KEY_ENTER);
                                 type_token("yard4"); ui_key(LV_KEY_ENTER); shot("config-tokens"); }   // already there: not added twice
static void s_tok_delete(void) { ui_config_debug_goto(14, 0); shot("config-token-delete"); }
static void s_tok_del_down(void) { sdl_mouse(SDL_MOUSEMOTION, 120, 214); sdl_mouse(SDL_MOUSEBUTTONDOWN, 120, 214); }   // the second row
static void s_tok_del_up(void)   { sdl_mouse(SDL_MOUSEBUTTONUP, 120, 214); }
static void s_tok_deleted(void)  { shot("config-tokens-after-delete"); }
static void s_tok_save_down(void) { sdl_mouse(SDL_MOUSEMOTION, 288, 18); sdl_mouse(SDL_MOUSEBUTTONDOWN, 288, 18); }
static void s_tok_save_up(void)   { sdl_mouse(SDL_MOUSEBUTTONUP, 288, 18); }
static void s_tok_scroll0(void) { sdl_mouse(SDL_MOUSEMOTION, 160, 232); sdl_mouse(SDL_MOUSEBUTTONDOWN, 160, 232); }
static void s_tok_scroll1(void) { sdl_mouse(SDL_MOUSEMOTION, 160, 160); }
static void s_tok_scroll2(void) { sdl_mouse(SDL_MOUSEMOTION, 160, 86); }
static void s_tok_scroll3(void) { sdl_mouse(SDL_MOUSEBUTTONUP, 160, 86); }   // after a pause: no fling
static void s_tok_audio(void)  { shot("config-audio-tokens"); }
static void s_done(void)
{
    note_lv_heap();
    printf("lvgl heap peak over the tour: %zu bytes (device pool is %d)\n", lv_peak_used, 48 * 1024);
    exit(0);
}
static const step_t tour[] = {
    { 500, s_splash_early }, { 2600, s_splash_mid }, { 2800, s_splash_tap }, { 3000, s_splash_tapped }, { 5300, s_config_root }, { 5500, s_wifi }, { 5600, s_wifi_failed }, { 5700, s_scan },
    { 6800, s_scan_shot }, { 7000, s_keyboard }, { 7100, s_typed }, { 7300, s_channels }, { 7500, s_channel }, { 7700, s_palette },
    { 7900, s_audio }, { 8000, s_sidetone }, { 8030, s_pttmode }, { 8040, s_server_addr }, { 8050, s_system }, { 8100, s_configure }, { 10800, s_ptt_idle }, { 11000, s_press1 }, { 11200, s_growing },
    { 11900, s_transmitting }, { 12300, s_joined_idle },
    { 12350, v1_down }, { 12400, v1_m1 }, { 12450, v1_m2 }, { 12500, v1_up }, { 12560, v1_shot },
    { 12600, v2_down }, { 12650, v2_m1 }, { 12700, v2_m2 }, { 12750, v2_up }, { 12810, v2_shot },
    { 12850, v3_down }, { 12900, v3_m1 }, { 12950, v3_m2 }, { 13000, v3_up }, { 13060, v3_shot },
    { 13100, v4_down }, { 13150, v4_m1 }, { 13200, v4_m2 }, { 13250, v4_up }, { 13310, v4_shot },
    { 13350, p_down }, { 13650, p_up }, { 14000, s_press2 }, { 14200, s_switching }, { 14900, s_switched },
    { 15100, s_chanlist }, { 15250, s_audio_limited }, { 15400, s_deny }, { 15700, s_denied }, { 16100, s_reconnecting },
    { 16500, s_update_on }, { 18000, s_update_splash }, { 18200, s_update_root },
    { 18300, s_choose }, { 18400, s_choose_open }, { 18500, s_pick_down }, { 18560, s_row_pressed }, { 18600, s_pick_up }, { 18700, s_picked },
    { 18800, s_rescan }, { 19300, s_rescanned }, { 19400, s_save_down }, { 19460, s_save_pressed }, { 19500, s_save_up }, { 19650, s_saved },
    { 19800, s_syslog_choice }, { 19900, s_syslog_down }, { 20000, s_syslog_up }, { 20150, s_syslog_shot },
    { 20200, s_back_down }, { 20280, s_back_pressed }, { 20320, s_back_up }, { 20450, s_back_done },
    { 20600, s_gate }, { 20700, s_gate_hold }, { 20800, s_gate_plus }, { 20900, s_gate_plus_up }, { 21000, s_gate_drag0 }, { 21100, s_gate_drag1 },
    { 21200, s_gate_drag2 }, { 21300, s_gate_moved }, { 21400, s_gate_saved }, { 21500, s_gate_saved_up }, { 21650, s_gate_after },
    { 21800, s_tok_empty }, { 21900, s_tok_typed }, { 22000, s_tok_more }, { 22100, s_tok_delete }, { 22200, s_tok_del_down }, { 22300, s_tok_del_up },
    { 22450, s_tok_deleted }, { 22550, s_tok_save_down }, { 22650, s_tok_save_up }, { 22800, s_tok_scroll0 }, { 22850, s_tok_scroll1 },
    { 22900, s_tok_scroll2 }, { 23200, s_tok_scroll3 }, { 23500, s_tok_audio }, { 23700, s_done },
};

// ---------------------------------------------------------------- main

int main(int argc, char **argv)
{
    const char *logo_path = "components/ui/splash_logo.bin";
    bool configured = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--logo") && i + 1 < argc) logo_path = argv[++i];
        else if (!strcmp(argv[i], "--shots") && i + 1 < argc) shot_dir = argv[++i];
        else if (!strcmp(argv[i], "--configured")) configured = true;
        else { fprintf(stderr, "usage: ui_sim [--logo FILE] [--shots DIR] [--configured]\n"); return 2; }
    }
    static uint8_t logo[SPLASH_LOGO_BYTES];
    FILE *f = fopen(logo_path, "rb");
    if (!f || fread(logo, 1, sizeof logo, f) != sizeof logo) { fprintf(stderr, "cannot read %s (make logo)\n", logo_path); return 1; }
    fclose(f);

    lv_init();
    lv_tick_set_cb(now_ms);
    lv_sdl_window_create(320, 240);
    lv_sdl_mouse_create();
    lv_indev_t *kbd = lv_sdl_keyboard_create();

    fs_init(configured);
    ui_sink_t sink = { .send = fs_send };
    uint32_t t0 = now_ms();
    ui_init(&sink, logo, t0);
    fs.snap.state = STATION_STATE_BOOT;

    // Hotkeys: an invisible focused object receives the keypad device's keys.
    lv_group_t *grp = lv_group_create();
    lv_obj_t *hot = lv_obj_create(lv_layer_top());
    lv_obj_set_size(hot, 1, 1);
    lv_obj_set_style_opa(hot, LV_OPA_TRANSP, 0);
    lv_group_add_obj(grp, hot);
    lv_obj_add_event_cb(hot, hotkey_cb, LV_EVENT_KEY, NULL);
    lv_indev_set_group(kbd, grp);

    if (!shot_dir) printf("hotkeys: c = two-finger swipe, d = drop server, x = deny next join; typing goes to an open text field\n");
    size_t step = 0;
    for (;;) {
        uint32_t now = now_ms();
        ui_tick(now);
        fs_tick(now);
        if (shot_dir && step < sizeof tour / sizeof tour[0] && now - t0 >= tour[step].at) tour[step++].fn();
        lv_timer_handler();
        usleep(4000);
    }
}
