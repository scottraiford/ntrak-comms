// Screen manager: which of the three screens is showing, and the boot flow
// (docs/ui.md §2). Policy about *why* lives in `station`; this file only
// reacts to its events.

#include "ui/ui_core.h"
#include "ui_internal.h"
#include "ui_theme.h"
#include "gesture.h"
#include <stdio.h>
#include <string.h>

#define SPLASH_MS 5000

typedef enum { SCR_SPLASH, SCR_PTT, SCR_CONFIG } screen_t;

static ui_sink_t sink;
static const station_snapshot_t empty_snap = { .joined = -1 };
static const station_snapshot_t *snap = &empty_snap;     // the port's copy; see ui_apply
static screen_t current = SCR_SPLASH;
static bool in_config, boot_splash, splash_done;
static uint32_t splash_deadline;
static gesture_state_t gest;

void ui_send(const station_cmd_t *cmd) { if (sink.send) sink.send(sink.ctx, cmd); }
const station_snapshot_t *ui_snapshot(void) { return snap; }

const char *ui_state_text(station_state_t s)
{
    switch (s) {
    case STATION_STATE_BOOT:            return "Booting";
    case STATION_STATE_UNCONFIGURED:    return "Not configured";
    case STATION_STATE_WIFI_CONNECTING: return "Connecting to WiFi";
    case STATION_STATE_WIFI_FAILED:     return "WiFi failed";
    case STATION_STATE_CONNECTING:      return "Connecting to server";
    case STATION_STATE_READY:           return "Ready";
    case STATION_STATE_BACKOFF:         return "Reconnecting";
    case STATION_STATE_UPDATE:          return "Remote config";
    }
    return "";
}

static void show(screen_t s)
{
    current = s;
    switch (s) {
    case SCR_SPLASH: lv_screen_load(ui_splash_screen()); break;
    case SCR_PTT:    ui_ptt_update(); lv_screen_load(ui_ptt_screen()); break;
    case SCR_CONFIG: lv_screen_load(ui_config_screen()); break;
    }
}

// "WiFi failed - wrong password"; just the state when there is nothing to add.
static const char *status_line(void)
{
    static char buf[96];
    if (snap->reason[0]) snprintf(buf, sizeof buf, "%s - %s", ui_state_text(snap->state), snap->reason);
    else snprintf(buf, sizeof buf, "%s", ui_state_text(snap->state));
    return buf;
}

static void show_splash_status(void)
{
    ui_splash_set_status(status_line());
    ui_splash_show_colored();
    show(SCR_SPLASH);
}

static void end_boot_splash(void)
{
    if (!boot_splash) return;
    boot_splash = false;
    splash_done = true;
    station_cmd_t c = { .kind = STATION_CMD_SPLASH_DONE };
    ui_send(&c);
}

void ui_init(const ui_sink_t *s, const uint8_t *logo, uint32_t now)
{
    sink = *s;
    snap = &empty_snap;
    gesture_init(&gest);
    ui_splash_build(logo);
    ui_ptt_build();
    ui_config_build();
    ui_splash_set_status(ui_state_text(STATION_STATE_BOOT));
    ui_splash_start_wipe(now);
    boot_splash = true;
    splash_deadline = now + SPLASH_MS;
    show(SCR_SPLASH);
}

void ui_tick(uint32_t now)
{
    ui_splash_tick(now);
    if (boot_splash && (int32_t)(now - splash_deadline) >= 0) {
        end_boot_splash();
        if (!in_config && snap->state == STATION_STATE_READY) show(SCR_PTT);
    }
}

void ui_open_config(void)
{
    if (in_config) return;
    in_config = true;
    end_boot_splash();            // a touch during the splash also ends the boot decision
    ui_config_open();
    show(SCR_CONFIG);
}

void ui_close_config(void)
{
    in_config = false;
    if (snap->state == STATION_STATE_READY) show(SCR_PTT);
    else show_splash_status();
}

void ui_debug_close_config(void) { ui_close_config(); }

void ui_apply(const station_evt_t *ev, const station_snapshot_t *s)
{
    snap = s;
    switch (ev->kind) {
    case STATION_EVT_STATE_CHANGED:
        if (in_config) {
            ui_config_update(ev);
        } else if (snap->state == STATION_STATE_READY) {
            if (splash_done && current != SCR_PTT) show(SCR_PTT);
        } else {
            if (current == SCR_PTT) show_splash_status();
            else ui_splash_set_status(status_line());
        }
        break;
    case STATION_EVT_OPEN_CONFIG:
        ui_open_config();
        break;
    case STATION_EVT_JOINING:      ui_ptt_joining(ev->arg); break;
    case STATION_EVT_JOINED:       ui_ptt_joined(ev->arg); break;
    case STATION_EVT_JOIN_DENIED:  ui_ptt_denied(ev->arg); break;
    case STATION_EVT_TRANSMITTING: ui_ptt_transmitting(ev->arg != 0); break;
    case STATION_EVT_TALKER_CHANGED:
        if (current == SCR_PTT) ui_ptt_update();
        break;
    case STATION_EVT_STATUS:
        if (in_config) ui_config_update(ev);
        break;
    case STATION_EVT_SCAN_RESULT:
    case STATION_EVT_CONFIG_CHANGED:
    case STATION_EVT_CHANNEL_LIST:
        if (in_config) ui_config_update(ev);
        else if (current == SCR_PTT) ui_ptt_update();
        break;
    case STATION_EVT_ERROR:
    case STATION_EVT_SERVER_LIST:
        if (in_config) ui_config_update(ev);
        break;
    }
}

void ui_touch_points(const touch_point_t *pts, int n, uint32_t now, bool *pressed, int16_t *x, int16_t *y)
{
    gesture_out_t out;
    gesture_t g = gesture_feed(&gest, pts, n, now, &out);
    *pressed = out.pressed; *x = out.x; *y = out.y;
    if (g != GESTURE_NONE) ui_two_finger_swipe();
}

bool ui_key(uint32_t key) { return in_config && ui_config_key(key); }

void ui_two_finger_swipe(void)
{
    if (!in_config) ui_open_config();      // from the PTT screen, and from the splash, where any touch would too
}
