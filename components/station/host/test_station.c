// The coordinator against mocked platform calls: boot flow, the PTT gating
// rule in every ordering, backoff, and configuration saves.
#include "check.h"
#include "station/station_core.h"
#include "contracts/station_schema.h"
#include "contracts/station_config.h"
#include "station_syslog.h"
#include <stdlib.h>
#include <string.h>

static uint32_t clock_ms = 1000;
static uint32_t now_ms(void *c) { (void)c; return clock_ms; }

// Mock call log
static int n_wifi_connect, n_scan, n_srv_connect, n_srv_disconnect, n_join, n_resolve, n_save;
static char last_ssid[33], last_join[32];
static bool mic_state;
static int n_mic_calls;
static void m_wifi_connect(void *c, const char *ssid, const char *psk) { (void)c; (void)psk; n_wifi_connect++; strncpy(last_ssid, ssid, 32); }
static void m_scan(void *c) { (void)c; n_scan++; }
static station_config_t last_cfg;
static void m_srv_connect(void *c, const station_config_t *cfg) { (void)c; last_cfg = *cfg; n_srv_connect++; }
// Discovery: whatever `disc` holds answers.
static station_server_t disc[STATION_SERVERS_MAX];
static int disc_n, n_discover, n_list_scanning;
static char disc_pin[65];
static int m_discover(void *c, const char *pin, station_server_t *out, int max)
{
    (void)c;
    n_discover++;
    snprintf(disc_pin, sizeof disc_pin, "%s", pin ? pin : "");
    int n = disc_n < max ? disc_n : max;
    memcpy(out, disc, (size_t)n * sizeof *out);
    return n;
}
static station_server_t server(const char *name, const char *host, uint16_t port, char fp_digit)
{
    station_server_t e = { .port = port, .users = 2, .max_users = 20 };
    snprintf(e.name, sizeof e.name, "%s", name);
    snprintf(e.host, sizeof e.host, "%s", host);
    memset(e.cert_fp, fp_digit, 64);
    return e;
}
static void m_srv_disconnect(void *c) { (void)c; n_srv_disconnect++; }
static void m_join(void *c, const char *ch) { (void)c; n_join++; strncpy(last_join, ch, 31); }
static void m_resolve(void *c, const station_config_t *cfg) { (void)c; (void)cfg; n_resolve++; }
static int n_tokens; static char last_tokens[STATION_TOKENS_LIST];
static void m_tokens(void *c, const char *list) { (void)c; n_tokens++; snprintf(last_tokens, sizeof last_tokens, "%s", list); }
static void m_mic(void *c, bool on) { (void)c; mic_state = on; n_mic_calls++; }
static uint32_t last_bitrate; static int n_bitrate;
static void m_bitrate(void *c, uint32_t b) { (void)c; last_bitrate = b; n_bitrate++; }
static void m_save(void *c, const station_config_t *cfg) { (void)c; (void)cfg; n_save++; }
static int n_update_mode, n_ota_serve, n_healthy, n_volume; static bool last_update_on; static uint8_t last_volume;
static void m_volume(void *c, uint8_t v) { (void)c; n_volume++; last_volume = v; }
static void m_update_mode(void *c, bool on) { (void)c; n_update_mode++; last_update_on = on; }
static void m_ota_serve(void *c) { (void)c; n_ota_serve++; }
static void m_healthy(void *c) { (void)c; n_healthy++; }

#define MAX_EV 128
static station_evt_t evs[MAX_EV]; static int ev_n;
static void m_publish(void *c, const station_evt_t *ev, const station_snapshot_t *snap)
{
    (void)c;
    CHECK(ev_n < MAX_EV);
    evs[ev_n++] = *ev;
    if (ev->kind == STATION_EVT_SERVER_LIST && snap->server_scanning) n_list_scanning++;
}
static int count(station_evt_kind_t k) { int n = 0; for (int i = 0; i < ev_n; i++) if (evs[i].kind == k) n++; return n; }
static const station_evt_t *last(station_evt_kind_t k) { for (int i = ev_n - 1; i >= 0; i--) if (evs[i].kind == k) return &evs[i]; return NULL; }
static void reset_log(void) { ev_n = 0; n_discover = n_list_scanning = 0; n_bitrate = 0; last_bitrate = 0; n_wifi_connect = n_scan = n_srv_connect = n_srv_disconnect = n_join = n_resolve = n_save = n_mic_calls = n_update_mode = n_ota_serve = n_healthy = n_tokens = 0; mic_state = false; }

static const station_ops_t ops = {
    .now_ms = now_ms, .wifi_connect = m_wifi_connect, .wifi_scan = m_scan, .server_connect = m_srv_connect,
    .server_disconnect = m_srv_disconnect, .server_join = m_join, .resolve_channels = m_resolve, .server_tokens = m_tokens,
    .mic_enable = m_mic, .set_bitrate = m_bitrate, .config_save = m_save, .publish = m_publish,
    .update_mode = m_update_mode, .ota_serve = m_ota_serve, .app_healthy = m_healthy, .set_volume = m_volume,
    .server_discover = m_discover,
};

static station_config_t configured(void)
{
    station_config_t c = { .port = 64738, .bitrate = 32000, .ptt_mode = STATION_PTT_MOMENTARY };   // the press-and-hold tests; latching has its own below
    strcpy(c.wifi_ssid, "layout"); strcpy(c.wifi_psk, "rails"); strcpy(c.host, "10.0.0.1"); strcpy(c.name, "tower");
    const char *ch[] = { "Lobby", "Red", "Blue", "Missing" };
    for (int i = 0; i < STATION_BUTTONS; i++) strcpy(c.buttons[i].channel, ch[i]);
    return c;
}

static void cmd(station_core_t *s, station_cmd_kind_t k, int index)
{
    station_cmd_t c = { .kind = k, .index = (uint8_t)index };
    station_core_command(s, &c);
}

// Bring a configured station to READY in channel 0 with buttons 0-2 available.
static station_core_t *ready_station(void)
{
    reset_log();
    station_config_t c = configured();
    station_core_t *s = station_core_create(&ops, &c);
    station_core_on_wifi_up(s, "10.0.0.7");
    station_core_on_server_connected(s);
    bool avail[STATION_BUTTONS] = { true, true, true, false };
    station_core_on_channels(s, avail);
    station_core_on_self_channel(s, "Lobby");
    CHECK(station_core_snapshot(s)->state == STATION_STATE_READY);
    CHECK(station_core_snapshot(s)->joined == 0);
    reset_log();
    return s;
}

int main(void)
{
    // ---- boot, unconfigured: nothing starts, config opens after the splash ----
    reset_log();
    station_config_t empty = { 0 };
    station_core_t *s = station_core_create(&ops, &empty);
    CHECK(station_core_snapshot(s)->state == STATION_STATE_UNCONFIGURED);
    CHECK(n_wifi_connect == 0);
    cmd(s, STATION_CMD_SPLASH_DONE, 0);
    CHECK(count(STATION_EVT_OPEN_CONFIG) == 1);
    station_core_destroy(s);

    // ---- boot, configured: WiFi starts during the splash; READY needs no config ----
    reset_log();
    station_config_t c = configured();
    s = station_core_create(&ops, &c);
    CHECK(station_core_snapshot(s)->state == STATION_STATE_WIFI_CONNECTING);
    CHECK(n_wifi_connect == 1 && !strcmp(last_ssid, "layout"));
    station_core_on_wifi_up(s, "10.0.0.7");
    CHECK(station_core_snapshot(s)->state == STATION_STATE_CONNECTING && n_srv_connect == 1);
    CHECK(station_core_snapshot(s)->reason[0] == 0);              // cleared on success
    CHECK(station_core_snapshot(s)->wifi_connected && !strcmp(station_core_snapshot(s)->ip, "10.0.0.7"));
    station_core_on_server_connected(s);
    CHECK(station_core_snapshot(s)->state == STATION_STATE_READY && n_resolve == 1);
    cmd(s, STATION_CMD_SPLASH_DONE, 0);
    CHECK(count(STATION_EVT_OPEN_CONFIG) == 0);
    station_core_destroy(s);

    // ---- boot, WiFi fails: config opens after the splash, whichever comes first ----
    reset_log(); c = configured(); s = station_core_create(&ops, &c);
    station_core_on_wifi_down(s, true, "wrong password");
    CHECK(station_core_snapshot(s)->state == STATION_STATE_WIFI_FAILED);
    CHECK(!strcmp(station_core_snapshot(s)->reason, "wrong password"));   // the reason reaches the snapshot
    CHECK(count(STATION_EVT_OPEN_CONFIG) == 0);                 // splash still running
    cmd(s, STATION_CMD_SPLASH_DONE, 0);
    CHECK(count(STATION_EVT_OPEN_CONFIG) == 1);
    station_core_destroy(s);
    reset_log(); c = configured(); s = station_core_create(&ops, &c);
    cmd(s, STATION_CMD_SPLASH_DONE, 0);
    CHECK(count(STATION_EVT_OPEN_CONFIG) == 0);
    station_core_on_wifi_down(s, true, "wrong password");
    CHECK(count(STATION_EVT_OPEN_CONFIG) == 1);
    station_core_destroy(s);

    // ---- PTT gate, order A: held, grow completes, then the server confirms ----
    s = ready_station();
    cmd(s, STATION_CMD_BUTTON_DOWN, 1);
    CHECK(count(STATION_EVT_JOINING) == 1 && last(STATION_EVT_JOINING)->arg == 1);
    CHECK(n_join == 1 && !strcmp(last_join, "Red"));
    CHECK(!mic_state);
    cmd(s, STATION_CMD_GROW_DONE, 1);
    CHECK(!mic_state);                                            // animation alone never opens the mic
    station_core_on_self_channel(s, "Red");
    CHECK(count(STATION_EVT_JOINED) == 1 && station_core_snapshot(s)->joined == 1);
    CHECK(mic_state && station_core_snapshot(s)->transmitting);
    CHECK(count(STATION_EVT_TRANSMITTING) == 1 && last(STATION_EVT_TRANSMITTING)->arg == 1);
    cmd(s, STATION_CMD_BUTTON_UP, 1);
    CHECK(!mic_state && last(STATION_EVT_TRANSMITTING)->arg == 0);
    // pressing the joined button again transmits immediately
    cmd(s, STATION_CMD_BUTTON_DOWN, 1);
    CHECK(mic_state && count(STATION_EVT_JOINING) == 1);
    cmd(s, STATION_CMD_BUTTON_UP, 1);
    CHECK(!mic_state);
    station_core_destroy(s);

    // ---- order B: the server confirms before the animation finishes ----
    s = ready_station();
    cmd(s, STATION_CMD_BUTTON_DOWN, 2);
    station_core_on_self_channel(s, "Blue");
    CHECK(count(STATION_EVT_JOINED) == 1 && !mic_state);
    cmd(s, STATION_CMD_GROW_DONE, 2);
    CHECK(mic_state);
    station_core_destroy(s);

    // ---- order C: released before the join confirms: joined, but never transmits ----
    s = ready_station();
    cmd(s, STATION_CMD_BUTTON_DOWN, 2);
    cmd(s, STATION_CMD_BUTTON_UP, 2);
    cmd(s, STATION_CMD_GROW_DONE, 2);
    station_core_on_self_channel(s, "Blue");
    CHECK(station_core_snapshot(s)->joined == 2 && !mic_state && count(STATION_EVT_TRANSMITTING) == 0);
    station_core_destroy(s);

    // ---- denied, and timed out ----
    s = ready_station();
    cmd(s, STATION_CMD_BUTTON_DOWN, 2);
    station_core_on_join_denied(s);
    CHECK(count(STATION_EVT_JOIN_DENIED) == 1 && station_core_snapshot(s)->joined == 0 && !mic_state);
    cmd(s, STATION_CMD_BUTTON_UP, 2);
    cmd(s, STATION_CMD_BUTTON_DOWN, 1);
    clock_ms += STATION_JOIN_TIMEOUT_MS + 1;
    station_core_tick(s);
    CHECK(count(STATION_EVT_JOIN_DENIED) == 2 && last(STATION_EVT_JOIN_DENIED)->arg == 1);
    station_core_destroy(s);

    // ---- unavailable button: ignored ----
    s = ready_station();
    cmd(s, STATION_CMD_BUTTON_DOWN, 3);
    CHECK(n_join == 0 && count(STATION_EVT_JOINING) == 0);
    station_core_destroy(s);

    // ---- server lost while transmitting: mic closes, backoff doubles, retry reconnects ----
    s = ready_station();
    cmd(s, STATION_CMD_BUTTON_DOWN, 0);
    CHECK(mic_state);
    station_core_on_server_lost(s, -2, "server unreachable");
    CHECK(!mic_state && station_core_snapshot(s)->state == STATION_STATE_BACKOFF && station_core_snapshot(s)->joined == -1);
    CHECK(!strcmp(station_core_snapshot(s)->reason, "server unreachable"));
    station_core_tick(s); CHECK(n_srv_connect == 0);
    clock_ms += STATION_BACKOFF_MIN_MS; station_core_tick(s);
    CHECK(n_srv_connect == 1 && station_core_snapshot(s)->state == STATION_STATE_CONNECTING);
    station_core_on_server_lost(s, -2, "server unreachable");
    clock_ms += STATION_BACKOFF_MIN_MS; station_core_tick(s); CHECK(n_srv_connect == 1);   // doubled: not yet
    clock_ms += STATION_BACKOFF_MIN_MS; station_core_tick(s); CHECK(n_srv_connect == 2);
    station_core_on_server_connected(s);                                                  // success resets backoff
    station_core_on_server_lost(s, -2, "server unreachable");
    clock_ms += STATION_BACKOFF_MIN_MS; station_core_tick(s); CHECK(n_srv_connect == 3);
    station_core_destroy(s);

    // ---- WiFi drops after having been ready: backoff, not configuration ----
    s = ready_station();
    cmd(s, STATION_CMD_SPLASH_DONE, 0);
    station_core_on_wifi_down(s, true, "wrong password");
    CHECK(station_core_snapshot(s)->state == STATION_STATE_BACKOFF && count(STATION_EVT_OPEN_CONFIG) == 0);
    clock_ms += STATION_BACKOFF_MIN_MS; station_core_tick(s);
    CHECK(n_wifi_connect == 1);
    station_core_destroy(s);

    // ---- saving a new SSID reconnects; saving a label does not ----
    s = ready_station();
    station_cmd_t f = { .kind = STATION_CMD_SET_FIELD, .field = STATION_FIELD_WIFI_SSID };
    strcpy(f.str, "other");
    station_core_command(s, &f);
    CHECK(!strcmp(station_core_snapshot(s)->config.wifi_ssid, "layout"));      // staged, not applied
    cmd(s, STATION_CMD_SAVE_CONFIG, 0);
    CHECK(n_save == 1 && count(STATION_EVT_CONFIG_CHANGED) == 1);
    CHECK(!strcmp(station_core_snapshot(s)->config.wifi_ssid, "other"));
    CHECK(n_srv_disconnect == 1 && n_wifi_connect == 1 && !strcmp(last_ssid, "other"));
    CHECK(station_core_snapshot(s)->state == STATION_STATE_WIFI_CONNECTING);
    station_core_destroy(s);
    s = ready_station();
    f = (station_cmd_t){ .kind = STATION_CMD_SET_FIELD, .field = STATION_FIELD_BUTTON_LABEL, .index = 2 };
    strcpy(f.str, "East");
    station_core_command(s, &f);
    cmd(s, STATION_CMD_SAVE_CONFIG, 0);
    CHECK(n_save == 1 && n_srv_disconnect == 0 && n_wifi_connect == 0 && n_resolve == 0);
    CHECK(!strcmp(station_core_snapshot(s)->config.buttons[2].label, "East"));
    CHECK(station_core_snapshot(s)->state == STATION_STATE_READY);
    // a changed channel binding re-resolves availability
    f = (station_cmd_t){ .kind = STATION_CMD_SET_FIELD, .field = STATION_FIELD_BUTTON_CHANNEL, .index = 3 };
    strcpy(f.str, "Blue");
    station_core_command(s, &f);
    cmd(s, STATION_CMD_SAVE_CONFIG, 0);
    CHECK(n_resolve == 1);
    // discard drops staged edits
    f = (station_cmd_t){ .kind = STATION_CMD_SET_FIELD, .field = STATION_FIELD_NAME };
    strcpy(f.str, "zzz");
    station_core_command(s, &f);
    cmd(s, STATION_CMD_DISCARD_CONFIG, 0);
    cmd(s, STATION_CMD_SAVE_CONFIG, 0);
    CHECK(!strcmp(station_core_snapshot(s)->config.name, "tower"));
    station_core_destroy(s);

    // ---- the confirmed channel arrives as a path; a bare-name binding matches its last component ----
    s = ready_station();
    cmd(s, STATION_CMD_BUTTON_DOWN, 2);
    station_core_on_self_channel(s, "Lobby/Blue");        // binding is the bare "Blue"
    CHECK(station_core_snapshot(s)->joined == 2 && count(STATION_EVT_JOIN_DENIED) == 0);
    cmd(s, STATION_CMD_BUTTON_UP, 2);
    station_core_destroy(s);
    s = ready_station();
    station_cmd_t pf = { .kind = STATION_CMD_SET_FIELD, .field = STATION_FIELD_BUTTON_CHANNEL, .index = 1 };
    strcpy(pf.str, "Lobby/Red");                          // a path binding matches exactly, not a same-named cousin
    station_core_command(s, &pf);
    cmd(s, STATION_CMD_SAVE_CONFIG, 0);
    station_core_on_self_channel(s, "Yard/Red");
    CHECK(station_core_snapshot(s)->joined == -1);
    station_core_on_self_channel(s, "Lobby/Red");
    CHECK(station_core_snapshot(s)->joined == 1);
    station_core_destroy(s);

    // ---- the server's channel list: held, re-resolves availability while READY, cleared on loss ----
    s = ready_station();
    station_channel_t ch[3] = { { "Lobby" }, { "Lobby/Red" }, { "Tower" } };
    station_core_on_channel_list(s, ch, 3);
    CHECK(station_core_snapshot(s)->channel_count == 3 && !strcmp(station_core_snapshot(s)->channels[2].path, "Tower"));
    CHECK(count(STATION_EVT_CHANNEL_LIST) == 1 && n_resolve == 1);
    station_core_on_server_lost(s, -2, "server unreachable");
    CHECK(station_core_snapshot(s)->channel_count == 0 && count(STATION_EVT_CHANNEL_LIST) == 2);
    station_core_destroy(s);

    // ---- the server's bandwidth limit caps the encoder; the configured value is kept ----
    reset_log(); c = configured(); s = station_core_create(&ops, &c);
    CHECK(n_bitrate == 1 && last_bitrate == 32000);                    // configured, no server yet
    station_core_on_server_bandwidth(s, 72000);                         // a stock server: 72000 - 19600 = 52400 > 32000
    CHECK(n_bitrate == 1 && station_core_snapshot(s)->effective_bitrate == 32000);
    station_core_on_server_bandwidth(s, 40000);                         // 40000 - 19600 = 20400 < 32000: capped
    CHECK(n_bitrate == 2 && last_bitrate == 20400 && station_core_snapshot(s)->config.bitrate == 32000);
    station_core_on_server_bandwidth(s, 10000);                         // absurdly low: the floor
    CHECK(last_bitrate == STATION_BITRATE_MIN);
    station_core_on_server_bandwidth(s, 0);                             // no limit: back to configured
    CHECK(last_bitrate == 32000);
    station_core_on_server_bandwidth(s, 40000);
    f = (station_cmd_t){ .kind = STATION_CMD_SET_FIELD, .field = STATION_FIELD_BITRATE, .arg = 16000 };
    station_core_command(s, &f);
    cmd(s, STATION_CMD_SAVE_CONFIG, 0);                                 // a save below the cap applies as configured
    CHECK(last_bitrate == 16000);
    station_core_destroy(s);

    // ---- scan ----
    s = ready_station();
    cmd(s, STATION_CMD_WIFI_SCAN, 0);
    CHECK(n_scan == 1);
    station_scan_entry_t e[2] = { { "a", true, -40 }, { "b", false, -60 } };
    station_core_on_scan(s, e, 2);
    CHECK(station_core_snapshot(s)->scan_count == 2 && count(STATION_EVT_SCAN_RESULT) == 1);
    station_core_destroy(s);

    // ---- talker changes publish once per change ----
    s = ready_station();
    station_core_on_talker(s, "Scott"); station_core_on_talker(s, "Scott"); station_core_on_talker(s, NULL);
    CHECK(count(STATION_EVT_TALKER_CHANGED) == 2);
    station_core_destroy(s);

    // ---- rollback: the image is declared healthy once per boot, on the first ServerSync ----
    reset_log();
    c = configured();
    s = station_core_create(&ops, &c);
    station_core_on_wifi_up(s, "10.0.0.7");
    CHECK(n_healthy == 0);
    station_core_on_server_connected(s);
    CHECK(n_healthy == 1);
    station_core_on_server_lost(s, -2, NULL);
    clock_ms += STATION_BACKOFF_MIN_MS; station_core_tick(s);
    station_core_on_server_connected(s);
    CHECK(n_healthy == 1);                                               // not again
    station_core_destroy(s);

    // ---- update mode: WiFi, then the page; never the server, never a join ----
    reset_log();
    c = configured();
    s = station_core_create(&ops, &c);
    station_core_set_update_mode(s, true, 80);
    CHECK(station_core_snapshot(s)->update_mode && n_wifi_connect == 1);
    station_core_on_wifi_up(s, "10.0.0.7");
    CHECK(station_core_snapshot(s)->state == STATION_STATE_UPDATE);
    CHECK(!strcmp(station_core_snapshot(s)->reason, "http://10.0.0.7/"));
    CHECK(n_ota_serve == 1 && n_srv_connect == 0);
    cmd(s, STATION_CMD_SPLASH_DONE, 0);
    CHECK(count(STATION_EVT_OPEN_CONFIG) == 0);                          // the splash stays, showing the URL
    cmd(s, STATION_CMD_BUTTON_DOWN, 0);
    CHECK(n_join == 0 && !mic_state);
    station_core_on_wifi_down(s, false, "signal lost");                   // WiFi comes and goes: the page comes back with it
    CHECK(station_core_snapshot(s)->state == STATION_STATE_BACKOFF);
    clock_ms += STATION_BACKOFF_MIN_MS; station_core_tick(s);
    CHECK(n_wifi_connect == 2 && n_srv_connect == 0);
    station_core_on_wifi_up(s, "10.0.0.8");
    CHECK(station_core_snapshot(s)->state == STATION_STATE_UPDATE && n_ota_serve == 2);
    CHECK(!strcmp(station_core_snapshot(s)->reason, "http://10.0.0.8/"));
    station_cmd_t um = { .kind = STATION_CMD_UPDATE_MODE, .arg = 0 };
    station_core_command(s, &um);
    CHECK(n_update_mode == 1 && !last_update_on);                         // the platform restarts
    station_core_destroy(s);

    // ---- entering update mode from a running station is the platform's restart ----
    s = ready_station();
    um.arg = 1; station_core_command(s, &um);
    CHECK(n_update_mode == 1 && last_update_on);
    station_core_destroy(s);

    // ---- remote configuration: a save is written now and applied by the restart, never a reconnect ----
    reset_log();
    c = configured();
    s = station_core_create(&ops, &c);
    station_core_set_update_mode(s, true, 8080);
    station_core_on_wifi_up(s, "10.0.0.7");
    f = (station_cmd_t){ .kind = STATION_CMD_SET_FIELD, .field = STATION_FIELD_WIFI_SSID }; strcpy(f.str, "other");
    station_core_command(s, &f);
    cmd(s, STATION_CMD_SAVE_CONFIG, 0);
    CHECK(n_save == 1 && !strcmp(station_core_snapshot(s)->config.wifi_ssid, "other"));
    CHECK(n_wifi_connect == 1 && n_srv_connect == 0 && station_core_snapshot(s)->state == STATION_STATE_UPDATE);
    CHECK(!strcmp(station_core_snapshot(s)->reason, "http://10.0.0.7:8080/"));   // a port other than 80 is shown
    station_core_destroy(s);

    // ---- the schema describes every field, with unique keys, and each entry round-trips ----
    {
        size_t n = 0;
        const station_schema_t *sc = station_schema(&n);
        for (int fld = 0; fld < STATION_FIELD_COUNT; fld++) CHECK(station_schema_find((station_field_t)fld) != NULL);
        for (size_t i = 0; i < n; i++) for (size_t j = i + 1; j < n; j++) CHECK(strcmp(sc[i].key, sc[j].key) || sc[i].per_button != sc[j].per_button);
        size_t ng = 0; const station_group_t *g = station_groups(&ng);
        for (size_t i = 0; i < n; i++) {
            bool known = false;
            for (size_t k = 0; k < ng; k++) if (!strcmp(g[k].id, sc[i].group)) known = true;
            CHECK(known);
            station_config_t cfg = { 0 };
            char out[STATION_STR_MAX];
            int idx = sc[i].per_button ? STATION_BUTTONS - 1 : 0;
            if (station_kind_numeric(sc[i].kind)) {
                CHECK(station_config_set_field(&cfg, sc[i].field, idx, NULL, sc[i].max));
                CHECK(station_config_get_field(&cfg, sc[i].field, idx, out, sizeof out) && atoi(out) == sc[i].max);
            } else if (sc[i].kind == STATION_KIND_TOKENS) {         // the longest list: 16 codes of 31 bytes
                char v[STATION_STR_MAX] = "";
                for (int k = 0; k < STATION_TOKENS_MAX; k++) {
                    size_t l = strlen(v);
                    if (k) v[l++] = ',';
                    memset(v + l, 'a' + k, STATION_TOKEN_LEN); v[l + STATION_TOKEN_LEN] = 0;
                }
                CHECK(strlen(v) == sc[i].max_len);
                CHECK(station_config_set_field(&cfg, sc[i].field, idx, v, 0));
                CHECK(station_config_get_field(&cfg, sc[i].field, idx, out, sizeof out) && !strcmp(out, v));
            } else {
                CHECK(sc[i].max_len > 0 && sc[i].max_len < sizeof out);
                char v[STATION_STR_MAX]; memset(v, 'x', sc[i].max_len); v[sc[i].max_len] = 0;
                CHECK(station_config_set_field(&cfg, sc[i].field, idx, v, 0));
                CHECK(station_config_get_field(&cfg, sc[i].field, idx, out, sizeof out) && !strcmp(out, v));   // max_len fits the struct
            }
        }
    }

    // ---- access tokens: one comma-joined list, kept tidy ----
    {
        char l[STATION_TOKENS_LIST], t[STATION_TOKEN_LEN + 1];
        station_tokens_normalize(l, sizeof l, "  yard , east end,,yard, 0123456789012345678901234567890123 ,b");
        CHECK(!strcmp(l, "yard,east end,b"));                        // trimmed; empty, repeated and over-long dropped
        CHECK(station_tokens_count(l) == 3 && station_tokens_count("") == 0);
        CHECK(station_tokens_get(l, 1, t, sizeof t) && !strcmp(t, "east end") && !station_tokens_get(l, 3, t, sizeof t));
        station_tokens_normalize(l, sizeof l, "1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17");
        CHECK(!strcmp(l, "1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16"));   // the server keeps sixteen
        CHECK(!station_tokens_add(l, sizeof l, "x"));                 // full
        CHECK(station_tokens_remove(l, sizeof l, 0) && !strcmp(l, "2,3,4,5,6,7,8,9,10,11,12,13,14,15,16") && !station_tokens_remove(l, sizeof l, 15));
        CHECK(station_tokens_add(l, sizeof l, " yard ") && !strcmp(l, "2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,yard"));
        l[0] = 0;
        CHECK(!station_tokens_add(l, sizeof l, "a,b") && !station_tokens_add(l, sizeof l, "  ") && l[0] == 0);
        CHECK(station_tokens_add(l, sizeof l, "yard") && !station_tokens_add(l, sizeof l, "yard"));   // once each
        CHECK(!station_tokens_add(l, sizeof l, "0123456789012345678901234567890123"));
        CHECK(station_tokens_remove(l, sizeof l, 0) && l[0] == 0);

        // a change while connected goes to the server as it is, without reconnecting
        station_core_t *ts = ready_station();
        reset_log();
        station_cmd_t f = { .kind = STATION_CMD_SET_FIELD, .field = STATION_FIELD_ACCESS_TOKENS };
        strcpy(f.str, " yard, east ");
        station_core_command(ts, &f);
        cmd(ts, STATION_CMD_SAVE_CONFIG, 0);
        CHECK(n_tokens == 1 && !strcmp(last_tokens, "yard,east"));
        CHECK(n_srv_disconnect == 0 && n_srv_connect == 0 && station_core_snapshot(ts)->state == STATION_STATE_READY);
        cmd(ts, STATION_CMD_SAVE_CONFIG, 0);
        CHECK(n_tokens == 1);                                        // unchanged: not sent again
        // and the next connection signs in with them
        station_core_on_server_lost(ts, -2, NULL);
        clock_ms += STATION_BACKOFF_MAX_MS; station_core_tick(ts);
        CHECK(n_srv_connect == 1 && !strcmp(last_cfg.access_tokens, "yard,east"));
        station_core_destroy(ts);
    }

    // ---- latching PTT (the default): first tap joins, next tap transmits, next stops ----
    {
        reset_log();
        station_config_t lc = configured();
        lc.ptt_mode = STATION_PTT_LATCHING;
        station_core_t *ls = station_core_create(&ops, &lc);
        station_core_on_wifi_up(ls, "10.0.0.7");
        station_core_on_server_connected(ls);
        bool all[STATION_BUTTONS] = { true, true, true, true };
        station_core_on_channels(ls, all);
        station_core_on_self_channel(ls, "Lobby");                       // joined button 0 at sync
        reset_log();
        cmd(ls, STATION_CMD_BUTTON_DOWN, 1); cmd(ls, STATION_CMD_BUTTON_UP, 1);   // a tap on Red: join only
        CHECK(n_join == 1 && !mic_state);
        cmd(ls, STATION_CMD_GROW_DONE, 1);
        station_core_on_self_channel(ls, "Red");
        CHECK(station_core_snapshot(ls)->joined == 1 && !mic_state);      // joined, not transmitting
        cmd(ls, STATION_CMD_BUTTON_DOWN, 1);
        CHECK(mic_state);                                                 // a tap: on
        cmd(ls, STATION_CMD_BUTTON_UP, 1);
        CHECK(mic_state);                                                 // the release does not end it
        cmd(ls, STATION_CMD_BUTTON_DOWN, 1); cmd(ls, STATION_CMD_BUTTON_UP, 1);
        CHECK(!mic_state);                                                // the next tap does
        cmd(ls, STATION_CMD_BUTTON_DOWN, 1); cmd(ls, STATION_CMD_BUTTON_UP, 1);
        CHECK(mic_state);
        cmd(ls, STATION_CMD_BUTTON_DOWN, 2); cmd(ls, STATION_CMD_BUTTON_UP, 2);   // another channel while latched on
        CHECK(!mic_state && n_join == 2);                                 // off first, then only a join
        cmd(ls, STATION_CMD_GROW_DONE, 2);
        station_core_on_self_channel(ls, "Blue");
        CHECK(!mic_state);
        cmd(ls, STATION_CMD_BUTTON_DOWN, 2);
        CHECK(mic_state);
        station_core_on_server_lost(ls, -2, NULL);
        CHECK(!mic_state);                                                // a lost server ends a latched transmission
        station_core_destroy(ls);
    }

    // ---- WiFi but no server address: the station finds the server (docs/server.md, "Discovery") ----
    reset_log(); disc_n = 0;
    c = configured();
    c.host[0] = 0;
    s = station_core_create(&ops, &c);
    CHECK(n_wifi_connect == 1 && n_discover == 0);                     // not before WiFi
    station_core_on_wifi_up(s, "10.0.0.7");
    CHECK(n_discover == 1 && disc_pin[0] == 0 && n_srv_connect == 0);   // nothing answered: nothing to connect to
    CHECK(station_core_snapshot(s)->state == STATION_STATE_BACKOFF);
    CHECK(!strcmp(station_core_snapshot(s)->reason, "no server found on the network"));
    cmd(s, STATION_CMD_SPLASH_DONE, 0);
    CHECK(count(STATION_EVT_OPEN_CONFIG) == 0);                         // not a configuration problem: retried
    disc[0] = server("ntrak", "10.0.0.9", 64740, 'a'); disc_n = 1;
    clock_ms += STATION_BACKOFF_MAX_MS; station_core_tick(s);
    CHECK(n_discover == 2 && n_srv_connect == 1);                       // one answered: that one
    CHECK(!strcmp(last_cfg.host, "10.0.0.9") && last_cfg.port == 64740 && last_cfg.cert_fp[0] == 0);
    CHECK(station_core_snapshot(s)->server_count == 1 && count(STATION_EVT_SERVER_LIST) == 2);
    CHECK(!strcmp(station_core_snapshot(s)->reason, "ntrak at 10.0.0.9"));
    CHECK(station_core_snapshot(s)->config.host[0] == 0);              // the address found is not configuration
    station_core_on_server_connected(s);
    CHECK(station_core_snapshot(s)->state == STATION_STATE_READY);
    CHECK(!strcmp(station_core_snapshot(s)->reason, "ntrak at 10.0.0.9"));   // ready, and saying where

    // a scan while connected: the list refreshes, nothing reconnects
    disc[1] = server("spare", "10.0.0.10", 64738, 'b'); disc_n = 2;
    reset_log();
    cmd(s, STATION_CMD_SERVER_SCAN, 0);
    CHECK(n_discover == 1 && disc_pin[0] == 0 && n_list_scanning == 1 && count(STATION_EVT_SERVER_LIST) == 2);
    CHECK(station_core_snapshot(s)->server_count == 2 && !station_core_snapshot(s)->server_scanning);
    CHECK(n_srv_connect == 0 && n_srv_disconnect == 0 && station_core_snapshot(s)->state == STATION_STATE_READY);

    // the second server appears while the first is lost: once ready, no screen is forced open
    station_core_on_server_lost(s, -2, "server unreachable");
    clock_ms += STATION_BACKOFF_MAX_MS; station_core_tick(s);
    CHECK(n_srv_connect == 0 && station_core_snapshot(s)->state == STATION_STATE_UNCONFIGURED);
    CHECK(!strcmp(station_core_snapshot(s)->reason, "2 servers found - choose one"));
    CHECK(count(STATION_EVT_OPEN_CONFIG) == 0);
    clock_ms += STATION_BACKOFF_MAX_MS; station_core_tick(s);
    CHECK(n_discover == 2);                                             // and no retrying: it waits for a choice

    // an address reconnects there, without discovery
    f = (station_cmd_t){ .kind = STATION_CMD_SET_FIELD, .field = STATION_FIELD_HOST }; strcpy(f.str, "192.168.8.1");
    station_core_command(s, &f);
    cmd(s, STATION_CMD_SAVE_CONFIG, 0);
    CHECK(n_srv_connect == 1 && n_discover == 2 && station_core_snapshot(s)->state == STATION_STATE_CONNECTING);
    CHECK(!strcmp(last_cfg.host, "192.168.8.1") && station_core_snapshot(s)->reason[0] == 0);
    station_core_on_server_connected(s);
    CHECK(station_core_snapshot(s)->reason[0] == 0);                    // a configured server needs no naming
    station_core_destroy(s);

    // ---- several servers at boot and none pinned: connect to none, open configuration ----
    reset_log(); disc_n = 2; n_srv_connect = 0;
    c = configured();
    c.host[0] = 0;
    s = station_core_create(&ops, &c);
    station_core_on_wifi_up(s, "10.0.0.7");
    CHECK(n_srv_connect == 0 && station_core_snapshot(s)->state == STATION_STATE_UNCONFIGURED);
    CHECK(station_core_snapshot(s)->server_count == 2 && !strcmp(station_core_snapshot(s)->servers[1].name, "spare"));
    CHECK(count(STATION_EVT_OPEN_CONFIG) == 0);                         // the splash is still up
    cmd(s, STATION_CMD_SPLASH_DONE, 0);
    CHECK(count(STATION_EVT_OPEN_CONFIG) == 1);
    // picking one pins it: the Server pane stages its certificate (either case) and port, no address
    f = (station_cmd_t){ .kind = STATION_CMD_SET_FIELD, .field = STATION_FIELD_CERT_FP };
    memset(f.str, 'B', 64); f.str[64] = 0;
    station_core_command(s, &f);
    f = (station_cmd_t){ .kind = STATION_CMD_SET_FIELD, .field = STATION_FIELD_PORT, .arg = 64738 }; strcpy(f.str, "64738");
    station_core_command(s, &f);
    cmd(s, STATION_CMD_SAVE_CONFIG, 0);
    CHECK(n_srv_connect == 1 && !strcmp(last_cfg.host, "10.0.0.10") && !strcmp(disc_pin, station_core_snapshot(s)->config.cert_fp));
    CHECK(!strcmp(last_cfg.cert_fp, station_core_snapshot(s)->config.cert_fp));   // the connection checks it too
    CHECK(!strcmp(station_core_snapshot(s)->reason, "spare at 10.0.0.10"));
    station_core_on_server_connected(s);
    CHECK(station_core_snapshot(s)->state == STATION_STATE_READY);
    // the pinned server gone, another still there: not that one
    station_core_on_server_lost(s, -2, "server unreachable");
    disc_n = 1;
    clock_ms += STATION_BACKOFF_MAX_MS; station_core_tick(s);
    CHECK(n_srv_connect == 1 && station_core_snapshot(s)->state == STATION_STATE_BACKOFF);
    CHECK(!strcmp(station_core_snapshot(s)->reason, "no server with this certificate found"));
    disc_n = 2;                                                         // back, at whatever address it now has
    strcpy(disc[1].host, "10.0.0.44");
    clock_ms += STATION_BACKOFF_MAX_MS; station_core_tick(s);
    CHECK(n_srv_connect == 2 && !strcmp(last_cfg.host, "10.0.0.44"));
    station_core_destroy(s);

    // ---- a scan with no WiFi finds nothing, without trying ----
    reset_log();
    c = configured();
    s = station_core_create(&ops, &c);
    cmd(s, STATION_CMD_SERVER_SCAN, 0);
    CHECK(n_discover == 0 && station_core_snapshot(s)->server_count == 0 && !station_core_snapshot(s)->server_scanning);
    CHECK(count(STATION_EVT_SERVER_LIST) == 2);
    station_core_destroy(s);

    // ---- volume: the Initial volume setting at boot, then live, clamped, never saved ----
    reset_log(); n_volume = 0;
    c = configured();
    c.initial_volume = 60;
    s = station_core_create(&ops, &c);
    CHECK(n_volume == 1 && last_volume == 60 && station_core_snapshot(s)->volume == 60);
    station_cmd_t vc = { .kind = STATION_CMD_SET_VOLUME, .arg = 30 };
    station_core_command(s, &vc);
    CHECK(n_volume == 2 && last_volume == 30 && station_core_snapshot(s)->volume == 30 && n_save == 0);
    station_core_command(s, &vc);                                       // unchanged: nothing to do
    CHECK(n_volume == 2);
    vc.arg = 250; station_core_command(s, &vc); CHECK(last_volume == 100);
    vc.arg = -5;  station_core_command(s, &vc); CHECK(last_volume == 0 && station_core_snapshot(s)->volume == 0);
    CHECK(station_core_snapshot(s)->config.initial_volume == 60);         // the drag never touches the setting
    station_cmd_t iv = { .kind = STATION_CMD_SET_FIELD, .field = STATION_FIELD_INITIAL_VOLUME, .arg = 90 };
    station_core_command(s, &iv);
    vc = (station_cmd_t){ .kind = STATION_CMD_SAVE_CONFIG }; station_core_command(s, &vc);
    CHECK(n_save == 1 && station_core_snapshot(s)->config.initial_volume == 90);
    CHECK(station_core_snapshot(s)->volume == 0 && n_volume == 4);       // saved, but not applied until the next boot
    station_core_destroy(s);

    // ---- syslog lines: RFC 5424 framing, key="value" messages, escaping, the clock ----
    {
        station_snapshot_t sn = { 0 };
        snprintf(sn.config.name, sizeof sn.config.name, "Yard tower");
        snprintf(sn.config.buttons[1].channel, sizeof sn.config.buttons[1].channel, "Lobby/Red");
        sn.joined = 1;
        station_syslog_ctx_t ctx = { .app = "ntrak-comms", .now = 0 };
        char line[512];
        station_evt_t ev = { .kind = STATION_EVT_JOINED, .arg = 1 };
        station_syslog_event(line, sizeof line, &ev, &sn, &ctx);
        CHECK(!strcmp(line, "<134>1 - Yard-tower ntrak-comms - join - event=\"joined\" button=2 channel=\"Lobby/Red\""));
        ev = (station_evt_t){ .kind = STATION_EVT_TRANSMITTING, .arg = 1 };
        station_syslog_event(line, sizeof line, &ev, &sn, &ctx);
        CHECK(!strcmp(line, "<134>1 - Yard-tower ntrak-comms - ptt - event=\"tx_start\" channel=\"Lobby/Red\""));
        ctx.now = 1735689600;                                          // 2025-01-01T00:00:00Z
        snprintf(sn.reason, sizeof sn.reason, "wrong \"password\"");
        ev = (station_evt_t){ .kind = STATION_EVT_STATE_CHANGED, .state = STATION_STATE_WIFI_FAILED };
        station_syslog_event(line, sizeof line, &ev, &sn, &ctx);
        CHECK(!strcmp(line, "<132>1 2025-01-01T00:00:00Z Yard-tower ntrak-comms - state - state=\"wifi_failed\" reason=\"wrong \\\"password\\\"\""));
        ev = (station_evt_t){ .kind = STATION_EVT_STATUS };
        CHECK(station_syslog_event(line, sizeof line, &ev, &sn, &ctx) == 0);   // ticks are not logged
        station_config_t a = sn.config, b = sn.config;
        b.bitrate = 24000; snprintf(b.wifi_psk, sizeof b.wifi_psk, "secret"); snprintf(b.buttons[2].label, 16, "Yard");
        station_syslog_config(line, sizeof line, &a, &b, &sn, &ctx);
        CHECK(!strcmp(line, "<133>1 2025-01-01T00:00:00Z Yard-tower ntrak-comms - config - wifi_psk=\"***\" b3_label=\"Yard\" bitrate=24000"));
        CHECK(station_syslog_config(line, sizeof line, &a, &a, &sn, &ctx) == 0);
        b = a; b.syslog_to = STATION_SYSLOG_SERVER;
        station_syslog_config(line, sizeof line, &a, &b, &sn, &ctx);
        CHECK(strstr(line, " - config - syslog_to=\"The server\"") != NULL);
    }

    // ---- where syslog goes: off, an address, or the server the station connects to ----
    {
        station_config_t sc = { .syslog_port = 1514 };
        char h[64]; uint16_t port = 0;
        CHECK(!station_syslog_dest(&sc, "10.0.0.9", h, sizeof h, &port));             // off
        sc.syslog_to = STATION_SYSLOG_ADDRESS;
        CHECK(!station_syslog_dest(&sc, "10.0.0.9", h, sizeof h, &port));             // an Address with none set
        snprintf(sc.syslog_host, sizeof sc.syslog_host, "logs.local");
        CHECK(station_syslog_dest(&sc, "10.0.0.9", h, sizeof h, &port) && !strcmp(h, "logs.local") && port == 1514);
        sc.syslog_to = STATION_SYSLOG_SERVER;
        CHECK(!station_syslog_dest(&sc, "", h, sizeof h, &port));                     // not found yet: nowhere
        CHECK(!station_syslog_dest(&sc, NULL, h, sizeof h, &port));
        CHECK(station_syslog_dest(&sc, "10.0.0.9", h, sizeof h, &port) && !strcmp(h, "10.0.0.9") && port == 514);
        station_config_set_field(&sc, STATION_FIELD_SYSLOG_TO, 0, NULL, 7);            // out of range: off
        CHECK(sc.syslog_to == STATION_SYSLOG_OFF);

        // the snapshot carries the server's address: configured, or found; kept after a loss
        reset_log(); disc_n = 1; strcpy(disc[0].host, "10.0.0.9");
        station_config_t cc = configured();
        station_core_t *cs = station_core_create(&ops, &cc);
        CHECK(station_core_snapshot(cs)->server_addr[0] == 0);
        station_core_on_wifi_up(cs, "10.0.0.7");
        CHECK(!strcmp(station_core_snapshot(cs)->server_addr, "10.0.0.1"));
        station_core_destroy(cs);
        cc.host[0] = 0;
        cs = station_core_create(&ops, &cc);
        station_core_on_wifi_up(cs, "10.0.0.7");
        CHECK(!strcmp(station_core_snapshot(cs)->server_addr, "10.0.0.9"));
        station_core_on_server_connected(cs);
        station_core_on_server_lost(cs, -2, "server unreachable");
        disc_n = 0;
        clock_ms += STATION_BACKOFF_MAX_MS; station_core_tick(cs);
        CHECK(!strcmp(station_core_snapshot(cs)->server_addr, "10.0.0.9"));            // nothing found: the last one stands
        station_core_destroy(cs);
    }
    DONE();
}
