// The whole station minus the hardware, against a real server: station_core
// drives the real Mumble client (TLS + UDP) through the bridge, with the
// audio pipeline and real libopus on both ends. As a talker it presses a
// button, waits for the join to be confirmed, "grows", and speaks a tone
// through the PTT gate; as a listener it joins and reports how many decoded
// frames were audible. `make host-voice` runs one of each.

#include "station/station_core.h"
#include "station/station_bridge.h"
#include "station/station_discover.h"
#include "audio_pipeline.h"
#include "transport_openssl.h"
#include "udp_posix.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
static uint32_t ops_now(void *c) { (void)c; return now_ms(); }

static const char *state_name(station_state_t s)
{
    static const char *n[] = { "boot", "unconfigured", "wifi-connecting", "wifi-failed", "connecting", "ready", "backoff", "update" };
    return (unsigned)s < sizeof n / sizeof n[0] ? n[s] : "?";
}
static const char *evt_name(station_evt_kind_t k)
{
    static const char *n[] = { "state", "open-config", "joining", "joined", "join-denied", "transmitting", "talker", "scan",
                               "config", "channels", "status", "error", "servers" };   // station_evt_kind_t order
    return (unsigned)k < sizeof n / sizeof n[0] ? n[k] : "?";
}

// ---- harness state ----
static audio_pipeline_t *pipe_;
static station_bridge_t *bridge;
static bool verbose, wifi_pending, mic_open;
static int  n_joining, n_denied, n_tx_on;

static void op_wifi_connect(void *c, const char *ssid, const char *psk) { (void)c; (void)ssid; (void)psk; wifi_pending = true; }
static void op_wifi_scan(void *c) { (void)c; }
static void op_mic(void *c, bool on) { (void)c; mic_open = on; audio_pipeline_set_mic_muted(pipe_, !on); }
static void op_bitrate(void *c, uint32_t b) { (void)c; audio_pipeline_set_bitrate(pipe_, (int)b); printf("[station] encoder bitrate %u bps\n", (unsigned)b); }
static void op_save(void *c, const station_config_t *cfg) { (void)c; (void)cfg; }
static void op_publish(void *c, const station_evt_t *ev, const station_snapshot_t *snap)
{
    (void)c;
    if (verbose || ev->kind != STATION_EVT_TALKER_CHANGED)
        printf("[station] %-12s state=%s arg=%d joined=%d tx=%d%s%s\n", evt_name(ev->kind), state_name(snap->state), ev->arg, snap->joined,
               snap->transmitting, snap->reason[0] ? " - " : "", snap->reason);
    if (ev->kind == STATION_EVT_SERVER_LIST && !snap->server_scanning)
        for (int k = 0; k < snap->server_count; k++)
            printf("[station]   server '%s' at %s:%u, %u/%u users, cert %.16s...\n", snap->servers[k].name, snap->servers[k].host,
                   snap->servers[k].port, snap->servers[k].users, snap->servers[k].max_users, snap->servers[k].cert_fp);
    if (ev->kind == STATION_EVT_JOINING) n_joining++;
    if (ev->kind == STATION_EVT_JOIN_DENIED) n_denied++;
    if (ev->kind == STATION_EVT_TRANSMITTING && ev->arg) n_tx_on++;
}

static void voice_rx(void *c, const audio_packet_t *pkt) { (void)c; audio_pipeline_receive(pipe_, pkt, now_ms()); }
static void on_log(void *u, int level, const char *msg) { (void)u; if (verbose || level <= 1) fprintf(stderr, "[mumble:%d] %s\n", level, msg); }

static double rms(const int16_t *x, int n) { double s = 0; for (int i = 0; i < n; i++) s += (double)x[i] * x[i]; return sqrt(s / n); }

#define WAIT_UNTIL(cond, ms) ({ bool ok_ = false; uint32_t t0_ = now_ms(); \
    while (now_ms() - t0_ < (ms)) { step(); if (cond) { ok_ = true; break; } } ok_; })

static station_core_t *core;
static void step(void)
{
    if (wifi_pending) { wifi_pending = false; station_core_on_wifi_up(core, "127.0.0.1"); }
    station_bridge_poll(bridge, 5);
    station_core_tick(core);
    usleep(2000);
}

int main(int argc, char **argv)
{
    const char *host = NULL, *user = "ntrak-station";
    int button = 1, talk_s = 0, listen_s = 0;
    bool use_udp = true;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = true;
        else if (!strcmp(argv[i], "--tcp")) use_udp = false;
        else if (i + 1 >= argc) { host = argv[i]; }
        else if (!strcmp(argv[i], "-u")) user = argv[++i];
        else if (!strcmp(argv[i], "-b")) button = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--talk")) talk_s = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--listen")) listen_s = atoi(argv[++i]);
        else host = argv[i];
    }
    if (!host) { fprintf(stderr, "usage: station_cli HOST|auto [-u NAME] [-b BUTTON] [--talk S | --listen S] [--tcp] [-v]\n"); return 2; }

    audio_pipeline_cfg_t pc = { .sample_rate = RATE, .frame_samples = F, .bitrate = 32000, .complexity = 5, .sidetone_db = -60, .volume = 100 };
    pipe_ = audio_pipeline_create(&audio_codec_libopus, &pc, malloc, malloc);
    mumble_transport_t *tr = transport_openssl_new();
    mumble_udp_t *udp = use_udp ? udp_posix_new() : NULL;

    station_config_t cfg = { .port = 64738, .bitrate = 64000, .initial_volume = 100, .sidetone_db = -60,   // above most limits: the clamp is exercised
                             .ptt_mode = STATION_PTT_MOMENTARY };                                       // the sequence below holds the button to talk
    strcpy(cfg.wifi_ssid, "host");
    snprintf(cfg.host, sizeof cfg.host, "%s", strcmp(host, "auto") ? host : "");   // "auto": find it (docs/server.md, "Discovery")
    snprintf(cfg.name, sizeof cfg.name, "%s", user);
    const char *chans[] = { "Lobby", "Red", "Blue", "Missing" };
    for (int i = 0; i < STATION_BUTTONS; i++) { strcpy(cfg.buttons[i].channel, chans[i]); snprintf(cfg.buttons[i].label, 16, "B%d", i + 1); }

    station_bridge_io_t io = { .voice_rx = voice_rx, .now_ms = now_ms, .log = on_log, .log_level = verbose ? 3 : 2 };
    bridge = station_bridge_create(NULL, tr, udp, &io);
    station_ops_t ops = {
        .ctx = bridge, .now_ms = ops_now, .wifi_connect = op_wifi_connect, .wifi_scan = op_wifi_scan,
        .server_connect = station_bridge_server_connect, .server_disconnect = station_bridge_server_disconnect,
        .server_join = station_bridge_server_join, .resolve_channels = station_bridge_resolve_channels,
        .server_tokens = station_bridge_server_tokens,
        .mic_enable = op_mic, .set_bitrate = op_bitrate, .config_save = op_save, .publish = op_publish,
        .server_discover = station_discover,
    };
    core = station_core_create(&ops, &cfg);
    station_bridge_set_core(bridge, core);

    if (!WAIT_UNTIL(station_core_snapshot(core)->state == STATION_STATE_READY && station_core_snapshot(core)->button_available[button], 15000)) {
        fprintf(stderr, "never ready with button %d available\n", button); return 1;
    }

    // Press the button: join, then the UI's grow animation completes 400 ms later.
    station_cmd_t down = { .kind = STATION_CMD_BUTTON_DOWN, .index = (uint8_t)button };
    station_core_command(core, &down);
    if (station_core_snapshot(core)->joined != button) {
        if (!WAIT_UNTIL(n_joining >= 1, 1000)) { fprintf(stderr, "no JOINING\n"); return 1; }
        uint32_t t0 = now_ms();
        while (now_ms() - t0 < 400) step();
        station_cmd_t grown = { .kind = STATION_CMD_GROW_DONE, .index = (uint8_t)button };
        station_core_command(core, &grown);
        if (!WAIT_UNTIL(station_core_snapshot(core)->joined == button || n_denied, 5000) || n_denied) { fprintf(stderr, "join not confirmed\n"); return 1; }
    }
    printf("in channel \"%s\" (button %d)\n", chans[button], button);
    if (talk_s <= 0) {                                         // a listener lets go; only the talker holds the gate open
        station_cmd_t up = { .kind = STATION_CMD_BUTTON_UP, .index = (uint8_t)button };
        station_core_command(core, &up);
    }

    if (talk_s > 0) {
        if (!WAIT_UNTIL(mic_open, 2000)) { fprintf(stderr, "mic never opened\n"); return 1; }
        printf("talking for %d s%s\n", talk_s, use_udp ? "" : " (tcp)");
        static int16_t tone[F];
        for (int i = 0; i < F; i++) tone[i] = (int16_t)(8000 * sin(2 * M_PI * 440 * i / RATE));
        int sent = 0;
        uint32_t t0 = now_ms(), next = t0;
        while (now_ms() - t0 < (uint32_t)talk_s * 1000) {
            audio_packet_t pkt;
            if (audio_pipeline_capture(pipe_, tone, &pkt)) { station_bridge_send_voice(bridge, &pkt); sent++; }
            next += 20;
            while ((int32_t)(next - now_ms()) > 0) step();
        }
        station_cmd_t up = { .kind = STATION_CMD_BUTTON_UP, .index = (uint8_t)button };
        station_core_command(core, &up);
        audio_packet_t tail;
        if (audio_pipeline_capture(pipe_, tone, &tail)) station_bridge_send_voice(bridge, &tail);   // terminator
        uint32_t t1 = now_ms(); while (now_ms() - t1 < 300) step();
        printf("sent %d frames, mic %s\n", sent, mic_open ? "open" : "closed");
    }

    if (listen_s > 0) {
        printf("listening for %d s\n", listen_s);
        static int16_t silence[F], out[F];
        int frames = 0, audible = 0, peak_talkers = 0;
        uint32_t t0 = now_ms(), next = t0;
        while (now_ms() - t0 < (uint32_t)listen_s * 1000) {
            audio_pipeline_render(pipe_, silence, out, now_ms());
            frames++;
            if (rms(out, F) > 1000) audible++;
            int t = audio_pipeline_active_talkers(pipe_);
            if (t > peak_talkers) peak_talkers = t;
            next += 20;
            while ((int32_t)(next - now_ms()) > 0) step();
        }
        printf("audible frames: %d of %d (peak talkers %d)\n", audible, frames, peak_talkers);
    }

    station_bridge_server_disconnect(bridge);
    station_bridge_destroy(bridge);
    station_core_destroy(core);
    audio_pipeline_destroy(pipe_);
    transport_openssl_free(tr);
    udp_posix_free(udp);
    return 0;
}
