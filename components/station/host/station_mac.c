// The whole station as a macOS program, for research, testing and demos.
//
// Two threads of our own, mirroring the device: the main thread owns SDL and
// LVGL (the UI task), a second owns station_core, the bridge and the Mumble
// client (the station task) - so the blocking TLS connect never touches the
// screen. SDL's audio callback is the audio task, paced by the sound card as
// I2S paces the device. Four mutex-guarded queues stand in for the FreeRTOS
// ones. Nothing in shared code changes for this file to exist.
//
//   right-click, a two-finger trackpad swipe, or `c`  ->  the two-finger swipe
//   configuration lives in a row of stations.csv      ->  ~/.ntrak-comms/stations.csv
//   logs, when there is no terminal                   ->  ~/.ntrak-comms/ntrak-comms.log

#include "ui/ui_core.h"
#include "station/station_core.h"
#include "station/station_bridge.h"
#include "station/station_discover.h"
#include "station_web_mac.h"
#include "station_syslog.h"
#include <netdb.h>
#include <sys/socket.h>
#include "contracts/station_config.h"
#include "audio_pipeline.h"
#include "transport_openssl.h"
#include "udp_posix.h"
#include "splash_logo.h"
#include "lvgl/lvgl.h"

#include <SDL.h>
#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

extern const audio_codec_ops_t audio_codec_libopus;

#define RATE 24000
#define F    480

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

// ---------------------------------------------------------------- queues

typedef struct { pthread_mutex_t m; uint8_t *buf; size_t esz, cap, head, count; } mq_t;

static void mq_init(mq_t *q, size_t esz, size_t cap)
{
    pthread_mutex_init(&q->m, NULL);
    q->buf = calloc(cap, esz); q->esz = esz; q->cap = cap; q->head = q->count = 0;
}
static bool mq_push(mq_t *q, const void *e)
{
    pthread_mutex_lock(&q->m);
    bool ok = q->count < q->cap;
    if (ok) { memcpy(q->buf + ((q->head + q->count) % q->cap) * q->esz, e, q->esz); q->count++; }
    pthread_mutex_unlock(&q->m);
    return ok;
}
static bool mq_pop(mq_t *q, void *e)
{
    pthread_mutex_lock(&q->m);
    bool ok = q->count > 0;
    if (ok) { memcpy(e, q->buf + q->head * q->esz, q->esz); q->head = (q->head + 1) % q->cap; q->count--; }
    pthread_mutex_unlock(&q->m);
    return ok;
}

static mq_t cmd_q, evt_q, tx_q, rx_q, cap_ring;
static pthread_mutex_t snap_m = PTHREAD_MUTEX_INITIALIZER;
static station_snapshot_t snap_shared;

// Keys from the SDL event watch to the UI loop. Written and read on the main thread.
static uint32_t key_ring[32];
static _Atomic unsigned key_w, key_r;
static void key_push(uint32_t k) { if (key_w - key_r < 32) key_ring[key_w++ % 32] = k; }

// The mic gate's five settings, re-read by the audio callback when the generation moves.
static _Atomic int a_gate, a_gate_level = STATION_GATE_LEVEL_DEFAULT, a_gate_attack = STATION_GATE_ATTACK_DEFAULT,
                   a_gate_hold = STATION_GATE_HOLD_DEFAULT, a_gate_release = STATION_GATE_RELEASE_DEFAULT, a_gate_gen;
static void gate_from(const station_config_t *c)
{
    a_gate = c->gate; a_gate_level = c->gate_level_dbfs; a_gate_attack = c->gate_attack_ms;
    a_gate_hold = c->gate_hold_ms; a_gate_release = c->gate_release_ms; a_gate_gen++;
}
static _Atomic int a_mic_muted = 1, a_volume = STATION_VOLUME_BOOT, a_sidetone = -12, a_bitrate = 32000, a_aec = 1, a_swipe, a_wifi_pending, a_scan_pending;

// ---------------------------------------------------------------- paths

static char home_dir[512], data_dir[600], exe_dir[1024], exe_path[1024];
static int g_argc; static char **g_argv; static bool update_mode;
#ifndef NTRAK_VERSION
#define NTRAK_VERSION "dev"
#endif

static void init_paths(void)
{
    const char *h = getenv("HOME");
    snprintf(home_dir, sizeof home_dir, "%s", h ? h : "/tmp");
    snprintf(data_dir, sizeof data_dir, "%s/.ntrak-comms", home_dir);
    mkdir(data_dir, 0755);
    char raw[1024]; uint32_t n = sizeof raw;
    if (_NSGetExecutablePath(raw, &n) == 0 && realpath(raw, exe_dir)) {
        snprintf(exe_path, sizeof exe_path, "%s", exe_dir);
        char *slash = strrchr(exe_dir, '/');
        if (slash) *slash = 0;
    } else snprintf(exe_dir, sizeof exe_dir, ".");
}

// The bundle's Resources first, then the repo layout when run from a checkout.
static bool resource(const char *name, char *out, size_t cap)
{
    snprintf(out, cap, "%s/../Resources/%s", exe_dir, name);
    if (access(out, R_OK) == 0) return true;
    snprintf(out, cap, "components/ui/%s", name);
    if (access(out, R_OK) == 0) return true;
    snprintf(out, cap, "components/station/web/%s", name);
    return access(out, R_OK) == 0;
}

// ---------------------------------------------------------------- configuration: a row of stations.csv

static const char *CSV_HEADER =
    "station,name,wifi_ssid,wifi_psk,host,port,cert_fp,"
    "b1_label,b1_channel,b1_color,b2_label,b2_channel,b2_color,"
    "b3_label,b3_channel,b3_color,b4_label,b4_channel,b4_color,bitrate,initial_volume,sidetone_db,ptt_mode,echo_cancel,mic_gate,gate_level_dbfs,gate_attack_ms,gate_hold_ms,gate_release_ms,"
    "ntp_server,timezone,syslog_to,syslog_host,syslog_port,led_brightness,access_tokens";

// Splits a CSV line in place; a field in double quotes may hold commas (the time zone does).
static int split(char *line, char **f, int max)
{
    int n = 0;
    char *p = line;
    while (n < max) {
        if (*p == '"') {                                      // quoted: copy down, "" is one quote
            char *w = ++p; f[n++] = w;
            for (;;) {
                if (*p == '"' && p[1] == '"') { *w++ = '"'; p += 2; }
                else if (*p == '"' || !*p) break;
                else *w++ = *p++;
            }
            if (*p == '"') p++;
            *w = 0;
            char *c = strchr(p, ',');
            if (!c) { char *nl = strpbrk(p, "\r\n"); if (nl) *nl = 0; return n; }
            p = c + 1;
            continue;
        }
        f[n++] = p;
        char *c = strchr(p, ',');
        if (!c) break;
        *c = 0; p = c + 1;
    }
    char *nl = strpbrk(f[n - 1], "\r\n");
    if (nl) *nl = 0;
    return n;
}

// CSV column -> field; the button columns are b<N>_<field>.
static bool column_field(const char *col, int *field, int *index)
{
    static const struct { const char *col; int field; } plain[] = {
        { "name", STATION_FIELD_NAME }, { "wifi_ssid", STATION_FIELD_WIFI_SSID }, { "wifi_psk", STATION_FIELD_WIFI_PSK },
        { "host", STATION_FIELD_HOST }, { "port", STATION_FIELD_PORT }, { "cert_fp", STATION_FIELD_CERT_FP },
        { "bitrate", STATION_FIELD_BITRATE }, { "initial_volume", STATION_FIELD_INITIAL_VOLUME }, { "sidetone_db", STATION_FIELD_SIDETONE }, { "ptt_mode", STATION_FIELD_PTT_MODE }, { "echo_cancel", STATION_FIELD_ECHO_CANCEL },
        { "mic_gate", STATION_FIELD_GATE }, { "gate_level_dbfs", STATION_FIELD_GATE_LEVEL }, { "gate_attack_ms", STATION_FIELD_GATE_ATTACK },
        { "gate_hold_ms", STATION_FIELD_GATE_HOLD }, { "gate_release_ms", STATION_FIELD_GATE_RELEASE },
        { "ntp_server", STATION_FIELD_NTP_SERVER }, { "timezone", STATION_FIELD_TIMEZONE }, { "syslog_to", STATION_FIELD_SYSLOG_TO },
        { "syslog_host", STATION_FIELD_SYSLOG_HOST }, { "syslog_port", STATION_FIELD_SYSLOG_PORT }, { "led_brightness", STATION_FIELD_LED_BRIGHTNESS },
        { "access_tokens", STATION_FIELD_ACCESS_TOKENS },
    };
    *index = 0;
    for (size_t k = 0; k < sizeof plain / sizeof plain[0]; k++) if (!strcmp(col, plain[k].col)) { *field = plain[k].field; return true; }
    if (col[0] == 'b' && col[1] >= '1' && col[1] <= '4' && col[2] == '_') {
        *index = col[1] - '1';
        if (!strcmp(col + 3, "label")) { *field = STATION_FIELD_BUTTON_LABEL; return true; }
        if (!strcmp(col + 3, "channel")) { *field = STATION_FIELD_BUTTON_CHANNEL; return true; }
        if (!strcmp(col + 3, "color")) { *field = STATION_FIELD_BUTTON_COLOR; return true; }
    }
    return false;
}

static void cfg_set(station_config_t *c, const char *col, const char *v)
{
    int field, index;
    if (column_field(col, &field, &index)) station_config_set_field(c, field, index, v, atoi(v));
}

// The row in CSV_HEADER's column order, from the shared getter.
static void cfg_row(const station_config_t *c, const char *station, char *out, size_t cap)
{
    static const char *cols[] = { "name", "wifi_ssid", "wifi_psk", "host", "port", "cert_fp",
        "b1_label", "b1_channel", "b1_color", "b2_label", "b2_channel", "b2_color",
        "b3_label", "b3_channel", "b3_color", "b4_label", "b4_channel", "b4_color", "bitrate", "initial_volume", "sidetone_db", "ptt_mode", "echo_cancel",
        "mic_gate", "gate_level_dbfs", "gate_attack_ms", "gate_hold_ms", "gate_release_ms",
        "ntp_server", "timezone", "syslog_to", "syslog_host", "syslog_port", "led_brightness", "access_tokens" };
    size_t n = (size_t)snprintf(out, cap, "%s", station);
    for (size_t k = 0; k < sizeof cols / sizeof cols[0] && n < cap; k++) {
        char v[STATION_STR_MAX] = "";
        int field, index;
        if (column_field(cols[k], &field, &index)) station_config_get_field(c, field, index, v, sizeof v);
        for (char *p = v; *p; p++) if (*p == '\n' || *p == '\r' || *p == '"') *p = ' ';
        n += (size_t)snprintf(out + n, cap - n, strchr(v, ',') ? ",\"%s\"" : ",%s", v);   // commas: quote the field
    }
}

static bool csv_load(const char *path, const char *station, station_config_t *cfg)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char hdr[1024], line[1024];
    if (!fgets(hdr, sizeof hdr, f)) { fclose(f); return false; }
    char *cols[40]; int nc = split(hdr, cols, 40);
    bool found = false;
    while (fgets(line, sizeof line, f)) {
        char *v[40]; int nv = split(line, v, 40);
        if (nv < 1 || strcmp(v[0], station)) continue;
        for (int i = 1; i < nv && i < nc; i++) if (v[i][0]) cfg_set(cfg, cols[i], v[i]);
        found = true;
        break;
    }
    fclose(f);
    return found;
}

static void csv_save(const char *path, const char *station, const station_config_t *cfg)
{
    char *lines[256]; int n = 0; bool replaced = false;
    char row[1024]; cfg_row(cfg, station, row, sizeof row);
    FILE *f = fopen(path, "r");
    if (f) {
        char line[1024];
        while (n < 255 && fgets(line, sizeof line, f)) {
            size_t len = strlen(station);
            if (n > 0 && !strncmp(line, station, len) && line[len] == ',') { lines[n++] = strdup(row); replaced = true; }
            else { char *nl = strpbrk(line, "\r\n"); if (nl) *nl = 0; lines[n++] = strdup(line); }
        }
        fclose(f);
    }
    if (n == 0) lines[n++] = strdup(CSV_HEADER);
    if (!replaced) lines[n++] = strdup(row);
    f = fopen(path, "w");
    if (!f) { fprintf(stderr, "cannot write %s: %s\n", path, strerror(errno)); return; }
    for (int i = 0; i < n; i++) { fprintf(f, "%s\n", lines[i]); free(lines[i]); }
    fclose(f);
    fprintf(stderr, "configuration saved to %s\n", path);
}

static void cfg_defaults(station_config_t *c)
{
    memset(c, 0, sizeof *c);
    snprintf(c->name, sizeof c->name, "mac-station");
    c->port = 64738; c->bitrate = 32000; c->sidetone_db = -12; c->initial_volume = STATION_VOLUME_BOOT; c->led_brightness = 100; c->echo_cancel = 1;
    c->gate_level_dbfs = STATION_GATE_LEVEL_DEFAULT; c->gate_attack_ms = STATION_GATE_ATTACK_DEFAULT;
    c->gate_hold_ms = STATION_GATE_HOLD_DEFAULT; c->gate_release_ms = STATION_GATE_RELEASE_DEFAULT;
    for (int i = 0; i < STATION_BUTTONS; i++) { snprintf(c->buttons[i].label, 16, "Button %d", i + 1); c->buttons[i].color = (uint8_t)(i * 2); }
}

// ---------------------------------------------------------------- the station thread

static station_core_t   *core;
static station_bridge_t *bridge;
static char csv_path[700], station_id[32], local_ip[16] = "127.0.0.1";

static void find_local_ip(void)
{
    struct ifaddrs *ifs = NULL;
    if (getifaddrs(&ifs) != 0) return;
    for (struct ifaddrs *i = ifs; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !strncmp(i->ifa_name, "lo", 2)) continue;
        inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, local_ip, sizeof local_ip);
        break;
    }
    freeifaddrs(ifs);
}

static uint32_t op_now(void *c) { (void)c; return now_ms(); }
static void op_wifi_connect(void *c, const char *s, const char *p) { (void)c; (void)s; (void)p; a_wifi_pending = 1; }
static void op_wifi_scan(void *c) { (void)c; a_scan_pending = 1; }
// The device persists a flag and reboots; the Mac re-executes itself with or without --update-mode.
static void op_update_mode(void *c, bool on)
{
    (void)c;
    char *args[64]; int n = 0;
    args[n++] = g_argv[0];
    for (int i = 1; i < g_argc && n < 62; i++) if (strcmp(g_argv[i], "--update-mode")) args[n++] = g_argv[i];
    if (on) args[n++] = "--update-mode";
    args[n] = NULL;
    fprintf(stderr, "restarting %s update mode\n", on ? "into" : "out of");
    execv(exe_path[0] ? exe_path : g_argv[0], args);
    fprintf(stderr, "execv failed: %s\n", strerror(errno));
}
// The page on port 8080 (80 needs root), the same HTML and API as the device.
#define MAC_WEB_PORT 8080
static uint16_t web_port = MAC_WEB_PORT;                // --port
static void web_snapshot(void *c, station_snapshot_t *out) { (void)c; pthread_mutex_lock(&snap_m); *out = snap_shared; pthread_mutex_unlock(&snap_m); }
static bool web_send(void *c, const station_cmd_t *cmd) { (void)c; return mq_push(&cmd_q, cmd); }
static void web_sleep_ms(int ms) { usleep((useconds_t)ms * 1000); }
static void op_ota_serve(void *c)
{
    (void)c;
    static char index_path[1024], logo_path[1024];
    if (!resource("index.html", index_path, sizeof index_path) || !resource("logo.jpg", logo_path, sizeof logo_path)) {
        fprintf(stderr, "remote configuration: index.html / logo.jpg not found (run from the repo or the bundle)\n");
        return;
    }
    station_web_io_t io = { .snapshot = web_snapshot, .send = web_send, .sleep_ms = web_sleep_ms,
                            .version = NTRAK_VERSION, .built = __DATE__, .partition = "mac" };
    if (station_web_mac_start(&io, index_path, logo_path, web_port) != 0)
        fprintf(stderr, "remote configuration: port %u is taken - another copy of the app? (--port N picks another)\n", web_port);
}
static void op_mic(void *c, bool on) { (void)c; a_mic_muted = !on; }
static void op_volume(void *c, uint8_t v) { (void)c; a_volume = v; }
static void op_bitrate(void *c, uint32_t b) { (void)c; a_bitrate = (int)b; fprintf(stderr, "encoder bitrate %u bps\n", (unsigned)b); }
// Syslog over UDP, like the device; `nc -ul 514` on this Mac shows the lines.
static int syslog_fd = -1; static struct sockaddr_in syslog_addr; static char syslog_host[64]; static uint16_t syslog_port;
static bool syslog_failed;                                   // this destination did not resolve; the next one is tried afresh
static void syslog_target(const station_config_t *cfg, const char *server_addr)
{
    char h[64]; uint16_t p = 0;
    if (!station_syslog_dest(cfg, server_addr, h, sizeof h, &p)) h[0] = 0;
    if (!strcmp(h, syslog_host) && p == syslog_port) return;
    if (syslog_fd >= 0) close(syslog_fd);
    syslog_fd = -1; syslog_failed = false;
    snprintf(syslog_host, sizeof syslog_host, "%s", h); syslog_port = p;
}
static void syslog_send(const char *line, size_t len)
{
    if (!len || !syslog_host[0] || syslog_failed) return;
    if (syslog_fd < 0) {
        struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *res = NULL;
        if (getaddrinfo(syslog_host, NULL, &hints, &res) != 0 || !res) { syslog_failed = true; fprintf(stderr, "syslog host not found\n"); return; }
        syslog_addr = *(struct sockaddr_in *)res->ai_addr; syslog_addr.sin_port = htons(syslog_port); freeaddrinfo(res);
        syslog_fd = socket(AF_INET, SOCK_DGRAM, 0);
    }
    sendto(syslog_fd, line, len, 0, (struct sockaddr *)&syslog_addr, sizeof syslog_addr);
}
static station_syslog_ctx_t syslog_ctx(void) { return (station_syslog_ctx_t){ .app = "ntrak-comms", .now = time(NULL) }; }
static void apply_timezone(const char *tz) { setenv("TZ", tz[0] ? tz : "UTC0", 1); tzset(); }
static station_config_t prev_cfg;
static void op_save(void *c, const station_config_t *cfg)
{
    (void)c;
    csv_save(csv_path, station_id, cfg);
    a_sidetone = cfg->sidetone_db;
    a_aec = cfg->echo_cancel;
    gate_from(cfg);
    char line[512]; station_syslog_ctx_t sc = syslog_ctx();
    pthread_mutex_lock(&snap_m);
    size_t n = station_syslog_config(line, sizeof line, &prev_cfg, cfg, &snap_shared, &sc);
    syslog_target(cfg, snap_shared.server_addr);
    pthread_mutex_unlock(&snap_m);
    if (strcmp(prev_cfg.timezone, cfg->timezone)) apply_timezone(cfg->timezone);
    prev_cfg = *cfg;
    syslog_send(line, n);
}
static uint32_t process_rss(void)
{
    struct mach_task_basic_info info;
    mach_msg_type_number_t n = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &n) != KERN_SUCCESS) return 0;
    return (uint32_t)info.resident_size;
}

static void op_publish(void *c, const station_evt_t *ev, const station_snapshot_t *snap)
{
    (void)c;
    pthread_mutex_lock(&snap_m);
    snap_shared = *snap;
    snap_shared.mem_internal_free = process_rss();       // the Mac's nearest equivalent: resident size
    snap_shared.mem_psram_free = 0;
    snprintf(snap_shared.version, sizeof snap_shared.version, "%s", NTRAK_VERSION);
    char line[512]; station_syslog_ctx_t sc = syslog_ctx();
    size_t n = station_syslog_event(line, sizeof line, ev, snap, &sc);
    syslog_target(&snap->config, snap->server_addr);         // "the server" follows it as it is found
    pthread_mutex_unlock(&snap_m);
    syslog_send(line, n);
    if (!mq_push(&evt_q, ev)) fprintf(stderr, "event queue full\n");
}

static void voice_rx(void *c, const audio_packet_t *pkt) { (void)c; mq_push(&rx_q, pkt); }
static void on_log(void *u, int level, const char *msg) { (void)u; if (level <= 2) fprintf(stderr, "[mumble] %s\n", msg); }

static void *station_thread(void *arg)
{
    (void)arg;
    station_cmd_t cmd;
    audio_packet_t pkt;
    uint32_t last_status = 0;
    for (;;) {
        while (mq_pop(&cmd_q, &cmd)) station_core_command(core, &cmd);
        if (now_ms() - last_status >= 5000) { last_status = now_ms(); station_core_publish_status(core); }
        if (atomic_exchange(&a_wifi_pending, 0)) station_core_on_wifi_up(core, local_ip);
        if (atomic_exchange(&a_scan_pending, 0)) {
            station_scan_entry_t e[3] = { { "LayoutNet", true, -42 }, { "Clubhouse", true, -55 }, { "Guest", false, -61 } };
            station_core_on_scan(core, e, 3);
        }
        if (!station_bridge_poll(bridge, 5)) usleep(5000);
        while (mq_pop(&tx_q, &pkt)) station_bridge_send_voice(bridge, &pkt);
        station_core_tick(core);
    }
    return NULL;
}

// ---------------------------------------------------------------- audio: SDL's callback is the audio task

static audio_pipeline_t *pipe_;
static SDL_AudioDeviceID dev_in, dev_out;

static void cap_cb(void *ud, Uint8 *stream, int len)
{
    (void)ud;
    if (len == F * 2) mq_push(&cap_ring, stream);          // drop on overflow; the next frame is 20 ms away
}

static void play_cb(void *ud, Uint8 *stream, int len)
{
    (void)ud;
    static int16_t mic[F];
    static int muted = -1, volume = -1, sidetone = -1000, bitrate = -1, aec = -1, gate_gen = -1;
    if (len != F * 2) { memset(stream, 0, (size_t)len); return; }
    if (!mq_pop(&cap_ring, mic)) memset(mic, 0, sizeof mic);
    int m = a_mic_muted, v = a_volume, s = a_sidetone, br = a_bitrate, ec = a_aec;
    if (m != muted) { muted = m; audio_pipeline_set_mic_muted(pipe_, muted); }
    if (v != volume) { volume = v; audio_pipeline_set_volume(pipe_, (uint8_t)volume); }
    if (s != sidetone) { sidetone = s; audio_pipeline_set_sidetone_db(pipe_, sidetone); }
    if (br != bitrate) { bitrate = br; audio_pipeline_set_bitrate(pipe_, bitrate); }
    if (ec != aec) { aec = ec; audio_pipeline_set_echo_cancel(pipe_, aec != 0); }
    if (gate_gen != a_gate_gen) { gate_gen = a_gate_gen; audio_pipeline_set_gate(pipe_, a_gate != 0, a_gate_level, a_gate_attack, a_gate_hold, a_gate_release); }
    uint32_t t = now_ms();
    audio_packet_t pkt;
    audio_pipeline_condition(pipe_, mic);
    if (audio_pipeline_capture(pipe_, mic, &pkt)) mq_push(&tx_q, &pkt);
    while (mq_pop(&rx_q, &pkt)) audio_pipeline_receive(pipe_, &pkt, t);
    audio_pipeline_render(pipe_, mic, (int16_t *)stream, t);
}

static bool audio_open(void)
{
    SDL_AudioSpec want = { .freq = RATE, .format = AUDIO_S16SYS, .channels = 1, .samples = F }, have;
    want.callback = play_cb;
    dev_out = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!dev_out) { fprintf(stderr, "no playback device: %s\n", SDL_GetError()); return false; }
    want.callback = cap_cb;
    dev_in = SDL_OpenAudioDevice(NULL, 1, &want, &have, 0);
    if (!dev_in) fprintf(stderr, "no capture device (%s); the mic is silent\n", SDL_GetError());
    SDL_PauseAudioDevice(dev_out, 0);
    if (dev_in) SDL_PauseAudioDevice(dev_in, 0);
    return true;
}

// ---------------------------------------------------------------- input: the two-finger swipe

// Runs inside SDL_PumpEvents on the main thread; it only sets a flag that the
// UI loop acts on outside LVGL's own event handling.
static int event_watch(void *ud, SDL_Event *e)
{
    (void)ud;
    static float wheel_acc; static uint32_t wheel_t0;
    if (e->type == SDL_MOUSEBUTTONDOWN && e->button.button == SDL_BUTTON_RIGHT) a_swipe = 1;
    else if (e->type == SDL_TEXTINPUT) {
        // UTF-8 from the OS keyboard layout; decode it so accented labels type as one glyph.
        const unsigned char *p = (const unsigned char *)e->text.text;
        while (*p) {
            uint32_t cp; int n;
            if (*p < 0x80) cp = *p, n = 1;
            else if ((*p & 0xE0) == 0xC0) cp = *p & 0x1F, n = 2;
            else if ((*p & 0xF0) == 0xE0) cp = *p & 0x0F, n = 3;
            else cp = *p & 0x07, n = 4;
            for (int i = 1; i < n && p[i]; i++) cp = cp << 6 | (p[i] & 0x3F);
            key_push(cp);
            p += n;
        }
    } else if (e->type == SDL_KEYDOWN) {
        switch (e->key.keysym.sym) {
        case SDLK_BACKSPACE: key_push(LV_KEY_BACKSPACE); break;
        case SDLK_RETURN: case SDLK_KP_ENTER: key_push(LV_KEY_ENTER); break;
        case SDLK_ESCAPE: key_push(LV_KEY_ESC); break;
        default: break;
        }
    }
    else if (e->type == SDL_MOUSEWHEEL) {
        // A two-finger trackpad swipe arrives as horizontal wheel motion.
        uint32_t t = now_ms();
        if (t - wheel_t0 > 400) wheel_acc = 0;
        wheel_t0 = t;
        wheel_acc += e->wheel.preciseX;
        if (wheel_acc > 24 || wheel_acc < -24) { a_swipe = 1; wheel_acc = 0; }
    }
    return 0;
}

static void ui_send(void *ctx, const station_cmd_t *cmd) { (void)ctx; mq_push(&cmd_q, cmd); }

// ---------------------------------------------------------------- main

int main(int argc, char **argv)
{
    g_argc = argc; g_argv = argv;
    init_paths();
    snprintf(csv_path, sizeof csv_path, "%s/stations.csv", data_dir);
    snprintf(station_id, sizeof station_id, "1");
    const char *server = NULL, *logo_arg = NULL;
    float zoom = 3.0f;
    int exit_after = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--csv") && i + 1 < argc) snprintf(csv_path, sizeof csv_path, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--station") && i + 1 < argc) snprintf(station_id, sizeof station_id, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--server") && i + 1 < argc) server = argv[++i];
        else if (!strcmp(argv[i], "--zoom") && i + 1 < argc) zoom = (float)atof(argv[++i]);
        else if (!strcmp(argv[i], "--logo") && i + 1 < argc) logo_arg = argv[++i];
        else if (!strcmp(argv[i], "--exit-after") && i + 1 < argc) exit_after = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--update-mode")) update_mode = true;
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) web_port = (uint16_t)atoi(argv[++i]);
        else { fprintf(stderr, "usage: ntrak-comms [--csv FILE] [--station ID] [--server HOST] [--zoom N] [--logo FILE] [--exit-after S] [--update-mode] [--port N]\n"); return 2; }
    }
    if (!isatty(2)) {                                        // launched from Finder: keep a log
        char log[700]; snprintf(log, sizeof log, "%s/ntrak-comms.log", data_dir);
        freopen(log, "a", stderr); setvbuf(stderr, NULL, _IOLBF, 0);
        freopen(log, "a", stdout); setvbuf(stdout, NULL, _IOLBF, 0);
    }
    fprintf(stderr, "ntrak-comms (mac): config %s station %s\n", csv_path, station_id);

    station_config_t cfg;
    cfg_defaults(&cfg);
    cfg.syslog_to = 0xff;                                    // unset: decided below, as the device decides it
    if (!csv_load(csv_path, station_id, &cfg)) fprintf(stderr, "no row '%s' in %s; using defaults (save in the configuration UI to create it)\n", station_id, csv_path);
    if (cfg.syslog_to == 0xff) cfg.syslog_to = cfg.syslog_host[0] ? STATION_SYSLOG_ADDRESS : STATION_SYSLOG_OFF;   // a row from before Syslog to
    if (server) snprintf(cfg.host, sizeof cfg.host, "%s", server);
    snprintf(cfg.wifi_ssid, sizeof cfg.wifi_ssid, "mac");     // the Mac has a network; the core proceeds to the server
    find_local_ip();
    a_sidetone = cfg.sidetone_db; a_bitrate = (int)cfg.bitrate; a_aec = cfg.echo_cancel; gate_from(&cfg);

    static uint8_t logo[SPLASH_LOGO_BYTES];
    char logo_path[1100];
    if (logo_arg) snprintf(logo_path, sizeof logo_path, "%s", logo_arg);
    else if (!resource("splash_logo.bin", logo_path, sizeof logo_path)) { fprintf(stderr, "splash_logo.bin not found\n"); return 1; }
    FILE *lf = fopen(logo_path, "rb");
    if (!lf || fread(logo, 1, sizeof logo, lf) != sizeof logo) { fprintf(stderr, "cannot read %s\n", logo_path); return 1; }
    fclose(lf);

    mq_init(&cmd_q, sizeof(station_cmd_t), 64);      // a remote save is 25 commands in one burst
    mq_init(&evt_q, sizeof(station_evt_t), 32);
    mq_init(&tx_q, sizeof(audio_packet_t), 8);
    mq_init(&rx_q, sizeof(audio_packet_t), 16);
    mq_init(&cap_ring, F * sizeof(int16_t), 4);

    audio_pipeline_cfg_t pc = { .sample_rate = RATE, .frame_samples = F, .bitrate = (int)cfg.bitrate, .complexity = 2,   // AUDIO_COMPLEXITY on the device
                                .sidetone_db = cfg.sidetone_db, .volume = STATION_VOLUME_BOOT, .echo_cancel = cfg.echo_cancel != 0 };
    pipe_ = audio_pipeline_create(&audio_codec_libopus, &pc, malloc, malloc);
    if (!pipe_) { fprintf(stderr, "audio pipeline failed\n"); return 1; }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS) != 0) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    lv_init();
    lv_tick_set_cb(now_ms);
    lv_display_t *disp = lv_sdl_window_create(320, 240);
    lv_sdl_window_set_zoom(disp, zoom);
    lv_sdl_window_set_title(disp, "NTrak Comms");
    lv_sdl_mouse_create();
    SDL_AddEventWatch(event_watch, NULL);
    audio_open();

    mumble_transport_t *tr = transport_openssl_new();
    mumble_udp_t *udp = udp_posix_new();
    station_bridge_io_t io = { .voice_rx = voice_rx, .now_ms = now_ms, .log = on_log, .log_level = 2 };
    bridge = station_bridge_create(NULL, tr, udp, &io);
    station_ops_t ops = {
        .ctx = bridge, .now_ms = op_now, .wifi_connect = op_wifi_connect, .wifi_scan = op_wifi_scan,
        .server_connect = station_bridge_server_connect, .server_disconnect = station_bridge_server_disconnect,
        .server_join = station_bridge_server_join, .resolve_channels = station_bridge_resolve_channels,
        .server_tokens = station_bridge_server_tokens,
        .mic_enable = op_mic, .set_bitrate = op_bitrate, .config_save = op_save, .publish = op_publish,
        .update_mode = op_update_mode, .ota_serve = op_ota_serve, .set_volume = op_volume,
        .server_discover = station_discover,
    };
    prev_cfg = cfg;
    apply_timezone(cfg.timezone);
    syslog_target(&cfg, NULL);
    core = station_core_create(&ops, &cfg);                 // publishes BOOT/WIFI_CONNECTING into evt_q
    station_core_set_update_mode(core, update_mode, web_port);
    station_bridge_set_core(bridge, core);

    ui_sink_t sink = { .send = ui_send };
    ui_init(&sink, logo, now_ms());

    {                                                        // the boot line, as the device sends one
        char msg[160], line[512]; size_t n = station_syslog_kv(msg, sizeof msg, 0, "version", NTRAK_VERSION);
        n = station_syslog_kv(msg, sizeof msg, n, "mode", update_mode ? "remote_config" : "normal"); (void)n;
        station_syslog_ctx_t sc = syslog_ctx();
        pthread_mutex_lock(&snap_m); size_t len = station_syslog_line(line, sizeof line, &snap_shared, &sc, SYSLOG_NOTICE, "boot", msg); pthread_mutex_unlock(&snap_m);
        syslog_send(line, len);
    }
    pthread_t th;
    pthread_create(&th, NULL, station_thread, NULL);

    uint32_t t0 = now_ms();
    station_evt_t ev;
    station_snapshot_t snap;
    for (;;) {
        while (mq_pop(&evt_q, &ev)) {
            pthread_mutex_lock(&snap_m);
            snap = snap_shared;
            pthread_mutex_unlock(&snap_m);
            ui_apply(&ev, &snap);
        }
        if (atomic_exchange(&a_swipe, 0)) ui_two_finger_swipe();
        while (key_r != key_w) {
            uint32_t k = key_ring[key_r++ % 32];
            if (!ui_key(k) && k == 'c') ui_two_finger_swipe();     // the hotkey, when no text field has the keyboard
        }
        ui_tick(now_ms());
        lv_timer_handler();
        if (exit_after && now_ms() - t0 > (uint32_t)exit_after * 1000) {
            pthread_mutex_lock(&snap_m);
            fprintf(stderr, "exit-after: state %d joined %d\n", snap_shared.state, snap_shared.joined);
            pthread_mutex_unlock(&snap_m);
            return 0;
        }
        usleep(4000);
    }
}
