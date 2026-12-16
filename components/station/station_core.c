#include "station/station_core.h"
#include "contracts/station_config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct station_core {
    station_ops_t      ops;
    station_snapshot_t snap;
    station_config_t   staged;
    bool     splash_done, ever_ready, wifi_up, mic_on;
    bool     update_mode, healthy;
    uint16_t web_port;
    bool     held[STATION_BUTTONS], grown[STATION_BUTTONS];
    int      joining;                    // button index, -1 none
    uint32_t join_deadline;
    uint32_t backoff_ms, retry_at;
    bool     retry_pending;
    char     found[sizeof ((station_snapshot_t *)0)->reason];   // "<name> at <ip>" when discovery found the server
};

// ---------------------------------------------------------------- helpers

static uint32_t now(station_core_t *s) { return s->ops.now_ms(s->ops.ctx); }

static void emit(station_core_t *s, station_evt_kind_t kind, int32_t arg)
{
    station_evt_t ev = { .kind = kind, .state = s->snap.state, .arg = arg };
    s->ops.publish(s->ops.ctx, &ev, &s->snap);
}

static void set_state(station_core_t *s, station_state_t st)
{
    if (s->snap.state == st) return;
    s->snap.state = st;
    emit(s, STATION_EVT_STATE_CHANGED, 0);
}

static void mic(station_core_t *s, bool on)
{
    if (s->mic_on == on) return;
    s->mic_on = on;
    s->snap.transmitting = on;
    s->ops.mic_enable(s->ops.ctx, on);
    emit(s, STATION_EVT_TRANSMITTING, on);
}

// A binding is a path ("Lobby/Red", "/" for the root) or a bare name,
// which matches the path's last component wherever it sits in the tree.
static int button_for(const station_core_t *s, const char *path)
{
    if (!path) return -1;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    for (int i = 0; i < STATION_BUTTONS; i++) {
        const char *b = s->snap.config.buttons[i].channel;
        if (!b[0]) continue;
        if (!strcmp(b, path)) return i;
        if (!strchr(b, '/') && base[0] && !strcmp(b, base)) return i;
    }
    return -1;
}

// Latching: a tap on the joined button toggles transmission; the first tap on another only joins.
static bool latching(const station_core_t *s) { return s->snap.config.ptt_mode != STATION_PTT_MOMENTARY; }

static void set_reason(station_core_t *s, const char *r)
{
    strncpy(s->snap.reason, r ? r : "", sizeof s->snap.reason - 1);
    s->snap.reason[sizeof s->snap.reason - 1] = 0;
}

static void leave_session(station_core_t *s)
{
    mic(s, false);
    s->snap.joined = -1;
    s->joining = -1;
    s->snap.talker_name[0] = 0;
    memset(s->snap.button_available, 0, sizeof s->snap.button_available);
    if (s->snap.channel_count) { s->snap.channel_count = 0; emit(s, STATION_EVT_CHANNEL_LIST, 0); }
}

// The encoder bitrate the server will accept: the configured one, capped so the
// packets with their overhead stay under max_bandwidth. Applied whenever
// either side of that changes.
static void apply_bitrate(station_core_t *s)
{
    uint32_t b = s->snap.config.bitrate;
    if (s->snap.max_bandwidth) {
        uint32_t room = s->snap.max_bandwidth > STATION_PACKET_OVERHEAD_BPS + STATION_BITRATE_MIN
                      ? s->snap.max_bandwidth - STATION_PACKET_OVERHEAD_BPS : STATION_BITRATE_MIN;
        if (b > room) b = room;
    }
    if (b < STATION_BITRATE_MIN) b = STATION_BITRATE_MIN;
    if (b != s->snap.effective_bitrate) {
        s->snap.effective_bitrate = b;
        if (s->ops.set_bitrate) s->ops.set_bitrate(s->ops.ctx, b);
    }
}

// WiFi is up in remote-configuration mode: the page's address is the status, and nothing else starts.
static void enter_update(station_core_t *s)
{
    char url[sizeof s->snap.reason];
    if (s->web_port && s->web_port != 80) snprintf(url, sizeof url, "http://%s:%u/", s->snap.ip, s->web_port);
    else snprintf(url, sizeof url, "http://%s/", s->snap.ip);
    set_reason(s, url);
    set_state(s, STATION_STATE_UPDATE);
    if (s->ops.ota_serve) s->ops.ota_serve(s->ops.ctx);
}

// Discovery, by the platform's server_discover; the list goes into the snapshot for the Server pane.
static int discover(station_core_t *s, const char *pin)
{
    int n = s->wifi_up && s->ops.server_discover
          ? s->ops.server_discover(s->ops.ctx, pin, s->snap.servers, STATION_SERVERS_MAX) : 0;
    s->snap.server_count = (uint8_t)(n < 0 ? 0 : n > STATION_SERVERS_MAX ? STATION_SERVERS_MAX : n);
    s->snap.server_scanning = false;
    emit(s, STATION_EVT_SERVER_LIST, s->snap.server_count);
    return s->snap.server_count;
}

static bool same_fp(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) if ((*a | 0x20) != (*b | 0x20)) return false;    // hex digits, either case
    return *a == *b;
}

// WiFi is up: the server. With no address configured it is found on the
// network first (a broadcast probe, docs/server.md "Discovery"): the pinned
// server if a certificate is set, else the only one that answered. Several
// answering with none pinned is a choice for whoever configures the station,
// not one to guess: the station connects to none and the Server pane lists
// them. Finding nothing is a lost connection like any other, retried with backoff.
static void connect_server(station_core_t *s)
{
    s->found[0] = 0;
    const station_config_t *cfg = &s->snap.config;
    if (cfg->host[0]) {
        snprintf(s->snap.server_addr, sizeof s->snap.server_addr, "%s", cfg->host);
        set_reason(s, NULL);
        set_state(s, STATION_STATE_CONNECTING);
        s->ops.server_connect(s->ops.ctx, cfg);
        return;
    }
    set_reason(s, "finding the server");
    set_state(s, STATION_STATE_CONNECTING);
    const char *pin = cfg->cert_fp[0] ? cfg->cert_fp : NULL;
    int n = discover(s, pin);
    const station_server_t *pick = NULL;
    for (int k = 0; pin && k < n && !pick; k++) if (same_fp(s->snap.servers[k].cert_fp, pin)) pick = &s->snap.servers[k];
    if (!pin && n == 1) pick = &s->snap.servers[0];
    if (!pick && !pin && n > 1) {
        char r[sizeof s->snap.reason];
        snprintf(r, sizeof r, "%d servers found - choose one", n);
        set_reason(s, r);
        set_state(s, STATION_STATE_UNCONFIGURED);
        if (s->splash_done && !s->ever_ready) emit(s, STATION_EVT_OPEN_CONFIG, 0);   // as at boot; later the splash says why
        return;
    }
    if (!pick) {
        station_core_on_server_lost(s, -2, pin ? "no server with this certificate found" : "no server found on the network");
        return;
    }
    snprintf(s->found, sizeof s->found, "%.27s at %s", pick->name[0] ? pick->name : "server", pick->host);   // fits the reason
    set_reason(s, s->found);
    snprintf(s->snap.server_addr, sizeof s->snap.server_addr, "%s", pick->host);
    station_config_t c = *cfg;
    snprintf(c.host, sizeof c.host, "%s", pick->host);
    c.port = pick->port;
    s->ops.server_connect(s->ops.ctx, &c);
}

static void start_connecting(station_core_t *s)
{
    if (!s->snap.config.wifi_ssid[0]) { set_state(s, STATION_STATE_UNCONFIGURED); return; }
    if (s->wifi_up) {
        if (s->update_mode) { enter_update(s); return; }
        connect_server(s);
    } else {
        set_state(s, STATION_STATE_WIFI_CONNECTING);
        s->ops.wifi_connect(s->ops.ctx, s->snap.config.wifi_ssid, s->snap.config.wifi_psk);
    }
}

static void schedule_retry(station_core_t *s)
{
    s->retry_at = now(s) + s->backoff_ms;
    s->retry_pending = true;
    if (s->backoff_ms < STATION_BACKOFF_MAX_MS) s->backoff_ms *= 2;
    if (s->backoff_ms > STATION_BACKOFF_MAX_MS) s->backoff_ms = STATION_BACKOFF_MAX_MS;
    set_state(s, STATION_STATE_BACKOFF);
}

// ---------------------------------------------------------------- lifecycle

station_core_t *station_core_create(const station_ops_t *ops, const station_config_t *cfg)
{
    station_core_t *s = ops->alloc ? ops->alloc(sizeof *s) : calloc(1, sizeof *s);
    if (!s) return NULL;
    s->ops = *ops;
    s->snap.config = *cfg;
    s->staged = *cfg;
    s->snap.joined = -1;
    s->joining = -1;
    s->backoff_ms = STATION_BACKOFF_MIN_MS;
    s->snap.state = STATION_STATE_BOOT;
    s->snap.volume = cfg->initial_volume > 100 ? 100 : cfg->initial_volume;   // saving a new Initial volume does not touch this
    if (s->ops.set_volume) s->ops.set_volume(s->ops.ctx, s->snap.volume);
    apply_bitrate(s);
    start_connecting(s);
    return s;
}

void station_core_destroy(station_core_t *s) { free(s); }

void station_core_set_update_mode(station_core_t *s, bool on, uint16_t port) { s->update_mode = on; s->snap.update_mode = on; s->web_port = port; }

void station_core_publish_status(station_core_t *s) { emit(s, STATION_EVT_STATUS, 0); }

const station_snapshot_t *station_core_snapshot(const station_core_t *s) { return &s->snap; }
bool station_core_mic_open(const station_core_t *s) { return s->mic_on; }

// ---------------------------------------------------------------- platform events

void station_core_on_wifi_up(station_core_t *s, const char *ip)
{
    s->wifi_up = true;
    s->snap.wifi_connected = true;
    set_reason(s, NULL);
    strncpy(s->snap.ip, ip ? ip : "", sizeof s->snap.ip - 1);
    if (s->snap.state == STATION_STATE_WIFI_CONNECTING || s->snap.state == STATION_STATE_WIFI_FAILED) {
        if (s->update_mode) { enter_update(s); return; }
        connect_server(s);
    }
}

void station_core_on_wifi_down(station_core_t *s, bool failed_to_associate, const char *reason)
{
    s->wifi_up = false;
    set_reason(s, reason);
    s->snap.wifi_connected = false;
    s->snap.ip[0] = 0;
    leave_session(s);
    if (s->snap.state == STATION_STATE_UNCONFIGURED) return;
    if (!s->ever_ready && failed_to_associate) {
        // The initial failure: configuration opens once the splash is over.
        set_state(s, STATION_STATE_WIFI_FAILED);
        if (s->splash_done) emit(s, STATION_EVT_OPEN_CONFIG, 0);
        return;
    }
    schedule_retry(s);
}

void station_core_on_scan(station_core_t *s, const station_scan_entry_t *e, int n)
{
    if (n > STATION_SCAN_MAX) n = STATION_SCAN_MAX;
    memcpy(s->snap.scan, e, (size_t)n * sizeof *e);
    s->snap.scan_count = (uint8_t)n;
    emit(s, STATION_EVT_SCAN_RESULT, n);
}

void station_core_on_server_connected(station_core_t *s)
{
    if (!s->healthy) { s->healthy = true; if (s->ops.app_healthy) s->ops.app_healthy(s->ops.ctx); }   // once per boot
    s->ever_ready = true;
    set_reason(s, s->found[0] ? s->found : NULL);     // a found server stays named: "Ready - ntrak at 10.0.0.9"
    s->backoff_ms = STATION_BACKOFF_MIN_MS;
    s->retry_pending = false;
    set_state(s, STATION_STATE_READY);
    s->ops.resolve_channels(s->ops.ctx, &s->snap.config);
}

void station_core_on_server_bandwidth(station_core_t *s, uint32_t max_bandwidth)
{
    s->snap.max_bandwidth = max_bandwidth;
    apply_bitrate(s);
    emit(s, STATION_EVT_CONFIG_CHANGED, 0);           // the Audio pane shows the limit
}

void station_core_on_server_lost(station_core_t *s, int error, const char *reason)
{
    leave_session(s);
    s->snap.last_error = error;
    if (reason) set_reason(s, reason);
    if (s->snap.state == STATION_STATE_READY || s->snap.state == STATION_STATE_CONNECTING)
        schedule_retry(s);
}

void station_core_on_channel_list(station_core_t *s, const station_channel_t *ch, int n)
{
    if (n > STATION_CHANNELS_MAX) n = STATION_CHANNELS_MAX;
    if (n > 0) memcpy(s->snap.channels, ch, (size_t)n * sizeof *ch);
    s->snap.channel_count = (uint8_t)n;
    emit(s, STATION_EVT_CHANNEL_LIST, n);
    if (s->snap.state == STATION_STATE_READY && n > 0) s->ops.resolve_channels(s->ops.ctx, &s->snap.config);
}

void station_core_on_channels(station_core_t *s, const bool available[STATION_BUTTONS])
{
    memcpy(s->snap.button_available, available, sizeof s->snap.button_available);
    emit(s, STATION_EVT_CONFIG_CHANGED, 0);
}

void station_core_on_self_channel(station_core_t *s, const char *channel)
{
    int idx = button_for(s, channel);
    s->snap.joined = (int8_t)idx;
    if (s->joining >= 0) {
        int j = s->joining;
        s->joining = -1;
        if (j == idx) {
            emit(s, STATION_EVT_JOINED, j);
            if (!latching(s) && s->held[j] && s->grown[j]) mic(s, true);     // momentary: confirmed AND grown AND still held
        } else {
            emit(s, STATION_EVT_JOIN_DENIED, j);
        }
        return;
    }
    if (idx >= 0) emit(s, STATION_EVT_JOINED, idx);
}

void station_core_on_join_denied(station_core_t *s)
{
    if (s->joining < 0) return;
    int j = s->joining;
    s->joining = -1;
    emit(s, STATION_EVT_JOIN_DENIED, j);
}

void station_core_on_talker(station_core_t *s, const char *name)
{
    const char *n = name ? name : "";
    if (!strcmp(s->snap.talker_name, n)) return;
    strncpy(s->snap.talker_name, n, sizeof s->snap.talker_name - 1);
    emit(s, STATION_EVT_TALKER_CHANGED, 0);
}

// ---------------------------------------------------------------- commands

static void save_config(station_core_t *s)
{
    const station_config_t *old = &s->snap.config, *new = &s->staged;
    bool wifi_changed = strcmp(old->wifi_ssid, new->wifi_ssid) || strcmp(old->wifi_psk, new->wifi_psk);
    bool server_changed = strcmp(old->host, new->host) || old->port != new->port ||
                          strcmp(old->name, new->name) || strcmp(old->cert_fp, new->cert_fp);
    bool tokens_changed = strcmp(old->access_tokens, new->access_tokens) != 0;
    bool channels_changed = false;
    for (int i = 0; i < STATION_BUTTONS; i++)
        if (strcmp(old->buttons[i].channel, new->buttons[i].channel)) channels_changed = true;

    if (old->ptt_mode != new->ptt_mode) mic(s, false);         // a latched transmission must not outlive its mode
    s->snap.config = *new;
    s->ops.config_save(s->ops.ctx, &s->snap.config);
    apply_bitrate(s);
    emit(s, STATION_EVT_CONFIG_CHANGED, 0);
    if (s->update_mode) return;        // remote configuration: saved now, applied by the restart that leaves it

    if (wifi_changed) {
        s->ops.server_disconnect(s->ops.ctx);
        leave_session(s);
        s->wifi_up = false;
        s->snap.wifi_connected = false;
        s->backoff_ms = STATION_BACKOFF_MIN_MS;
        s->retry_pending = false;
        start_connecting(s);
    } else if (server_changed) {
        s->ops.server_disconnect(s->ops.ctx);
        leave_session(s);
        s->retry_pending = false;
        if (s->wifi_up) start_connecting(s);
    } else {
        // A new list goes to the server as it is; one that lacks the code of the channel the
        // station is in gets it moved to Lobby, which arrives as a channel change like any other.
        if (tokens_changed && s->ops.server_tokens) s->ops.server_tokens(s->ops.ctx, s->snap.config.access_tokens);
        if (channels_changed && s->snap.state == STATION_STATE_READY) s->ops.resolve_channels(s->ops.ctx, &s->snap.config);
    }
}

void station_core_command(station_core_t *s, const station_cmd_t *cmd)
{
    int i = cmd->index < STATION_BUTTONS ? cmd->index : 0;
    switch (cmd->kind) {
    case STATION_CMD_SPLASH_DONE:
        s->splash_done = true;
        if (s->snap.state == STATION_STATE_UNCONFIGURED || s->snap.state == STATION_STATE_WIFI_FAILED)
            emit(s, STATION_EVT_OPEN_CONFIG, 0);
        break;

    case STATION_CMD_BUTTON_DOWN:
        s->held[i] = true;
        if (s->snap.state != STATION_STATE_READY || !s->snap.button_available[i]) break;
        if (s->snap.joined == i) { mic(s, latching(s) ? !s->mic_on : true); break; }   // already there: transmit (or, latched, toggle)
        if (s->joining >= 0) break;                                  // one join at a time
        mic(s, false);                                               // never keep transmitting into a channel being left
        s->joining = i;
        s->grown[i] = false;
        s->join_deadline = now(s) + STATION_JOIN_TIMEOUT_MS;
        emit(s, STATION_EVT_JOINING, i);
        s->ops.server_join(s->ops.ctx, s->snap.config.buttons[i].channel);
        break;

    case STATION_CMD_BUTTON_UP:
        s->held[i] = false;
        if (!latching(s) && s->mic_on && s->snap.joined == i) mic(s, false);   // latched: the next tap ends it
        break;

    case STATION_CMD_GROW_DONE:
        s->grown[i] = true;
        if (!latching(s) && s->snap.joined == i && s->held[i] && s->joining < 0) mic(s, true);
        break;

    case STATION_CMD_SET_FIELD:
        station_config_set_field(&s->staged, cmd->field, cmd->index, cmd->str, cmd->arg);
        break;
    case STATION_CMD_SAVE_CONFIG:
        save_config(s);
        break;
    case STATION_CMD_DISCARD_CONFIG:
        s->staged = s->snap.config;
        break;
    case STATION_CMD_WIFI_SCAN:
        s->snap.scan_count = 0;
        s->ops.wifi_scan(s->ops.ctx);
        break;
    case STATION_CMD_RECONNECT:
        s->ops.server_disconnect(s->ops.ctx);
        leave_session(s);
        s->retry_pending = false;
        start_connecting(s);
        break;
    case STATION_CMD_SET_VOLUME: {
        uint8_t v = (uint8_t)(cmd->arg < 0 ? 0 : cmd->arg > 100 ? 100 : cmd->arg);
        if (v == s->snap.volume) break;
        s->snap.volume = v;                                      // published with the next event; the UI draws its own copy
        if (s->ops.set_volume) s->ops.set_volume(s->ops.ctx, v);
        break;
    }
    case STATION_CMD_SERVER_SCAN:
        s->snap.server_scanning = true;
        emit(s, STATION_EVT_SERVER_LIST, s->snap.server_count);     // the pane says it is looking
        discover(s, NULL);
        break;
    case STATION_CMD_UPDATE_MODE:
        if (s->ops.update_mode) s->ops.update_mode(s->ops.ctx, cmd->arg != 0);   // the platform restarts; nothing to do here
        break;
    }
}

void station_core_tick(station_core_t *s)
{
    uint32_t t = now(s);
    if (s->retry_pending && (int32_t)(t - s->retry_at) >= 0) {
        s->retry_pending = false;
        start_connecting(s);
    }
    if (s->joining >= 0 && (int32_t)(t - s->join_deadline) >= 0) {
        int j = s->joining;
        s->joining = -1;
        emit(s, STATION_EVT_JOIN_DENIED, j);
    }
}
