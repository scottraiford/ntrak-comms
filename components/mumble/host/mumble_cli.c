// Host CLI: connect to a Mumble server, print what happens, optionally join a
// channel and send or count voice packets. Used by `make host-itest` to
// prove the framing end to end through a real server with no codec involved:
// the server relays Opus payloads verbatim, so a recognisable fake payload
// round-trips untouched.

#include "mumble/mumble.h"
#include "transport_openssl.h"
#include "udp_posix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static const char *state_name(mumble_state_t s)
{
    switch (s) {
    case MUMBLE_DISCONNECTED: return "disconnected";
    case MUMBLE_CONNECTING: return "connecting";
    case MUMBLE_AUTHENTICATING: return "authenticating";
    case MUMBLE_READY: return "ready";
    }
    return "?";
}

typedef struct {
    bool verbose;
    FILE    *dump;
    int  joined_channel;       // from SELF_CHANNEL
    unsigned voice_count, voice_udp;
    uint32_t voice_sessions[16];
    unsigned voice_session_count;
    unsigned denied;
} ctx_t;

static void on_log(void *user, int level, const char *msg)
{
    static const char *lv[] = { "E", "W", "I", "D" };
    fprintf(stderr, "[%s] %s\n", lv[level], msg);
}

static void on_event(void *user, const mumble_event_t *ev)
{
    ctx_t *x = user;
    switch (ev->kind) {
    case MUMBLE_EVT_STATE:
        printf("state: %s (error %d)\n", state_name(ev->state.state), ev->state.error);
        break;
    case MUMBLE_EVT_SERVER_SYNC:
        printf("synced: session=%u max_bandwidth=%u welcome=\"%s\"\n",
               ev->sync.session, ev->sync.max_bandwidth, ev->sync.welcome);
        break;
    case MUMBLE_EVT_CODEC:
        printf("codec: opus=%d\n", ev->codec.opus);
        break;
    case MUMBLE_EVT_CHANNEL:
        printf("channel [%u] parent=%u \"%s\"\n", ev->channel.id, ev->channel.parent, ev->channel.name);
        break;
    case MUMBLE_EVT_CHANNEL_REMOVED:
        printf("channel [%u] removed\n", ev->channel_removed.id);
        break;
    case MUMBLE_EVT_USER:
        printf("user session=%u channel=%u \"%s\"\n", ev->user.session, ev->user.channel, ev->user.name);
        break;
    case MUMBLE_EVT_USER_REMOVED:
        printf("user session=%u removed\n", ev->user_removed.session);
        break;
    case MUMBLE_EVT_SELF_CHANNEL:
        printf("joined channel %u\n", ev->self_channel.channel);
        x->joined_channel = (int)ev->self_channel.channel;
        break;
    case MUMBLE_EVT_PERMISSION_DENIED:
        printf("permission denied: type=%u channel=%u \"%s\"\n", ev->denied.type, ev->denied.channel, ev->denied.reason);
        x->denied++;
        break;
    case MUMBLE_EVT_REJECT:
        printf("rejected: type=%u \"%s\"\n", ev->reject.type, ev->reject.reason);
        break;
    case MUMBLE_EVT_TEXT:
        printf("text from %u: %s\n", ev->text.actor, ev->text.text);
        break;
    case MUMBLE_EVT_UDP:
        printf("udp: %s\n", ev->udp.up ? "up" : "down (tunnel)");
        break;
    case MUMBLE_EVT_VOICE: {
        x->voice_count++;
        if (ev->voice.udp) x->voice_udp++;
        bool seen = false;
        for (unsigned i = 0; i < x->voice_session_count; i++) if (x->voice_sessions[i] == ev->voice.session) seen = true;
        if (!seen && x->voice_session_count < 16) x->voice_sessions[x->voice_session_count++] = ev->voice.session;
        if (x->dump) {                                   // -d: session, length, Opus payload, for offline decoding
            uint32_t sess = ev->voice.session; uint16_t n = (uint16_t)ev->voice.len;
            fwrite(&sess, 4, 1, x->dump); fwrite(&n, 2, 1, x->dump); fwrite(ev->voice.data, 1, n, x->dump);
        }
        if (x->verbose)
            printf("voice from %u seq=%lld len=%zu target=%u%s\n", ev->voice.session,
                   (long long)ev->voice.sequence, ev->voice.len, ev->voice.target, ev->voice.last ? " last" : "");
        break;
    }
    }
}

static void usage(void)
{
    fprintf(stderr,
        "usage: mumble_cli HOST [-p PORT] [-u USER] [-P PASSWORD] [-f SHA256HEX]\n"
        "                  [-j CHANNEL] [-s N] [-l SECONDS] [-d FILE] [-v] [--tcp]\n"
        "  --tcp  no UDP: voice over the TLS tunnel only\n"
        "  -j  join CHANNEL by name once synced\n"
        "  -s  send N fake 20 ms voice packets, then exit\n"
        "  -l  listen for SECONDS, counting voice packets, then exit\n"
        "  -d  write each received voice packet (u32 session, u16 length, Opus) to FILE\n");
    exit(2);
}

// Poll until predicate holds or deadline passes; returns false on deadline/disconnect.
#define WAIT_UNTIL(cond, ms) ({ bool ok_ = false; uint32_t t0_ = now_ms(); \
    while (now_ms() - t0_ < (ms)) { mumble_client_poll(c, 50); \
        if (mumble_client_state(c) == MUMBLE_DISCONNECTED) break; if (cond) { ok_ = true; break; } } ok_; })

int main(int argc, char **argv)
{
    if (argc < 2) usage();
    const char *host = argv[1], *user = "ntrak-cli", *password = NULL, *fp = NULL, *join = NULL;
    int port = 64738, send_n = 0, listen_s = 0;
    bool use_udp = true;
    ctx_t x = { .joined_channel = -1 };
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) x.verbose = true;
        else if (!strcmp(argv[i], "--tcp")) use_udp = false;
        else if (i + 1 >= argc) usage();
        else if (!strcmp(argv[i], "-p")) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-u")) user = argv[++i];
        else if (!strcmp(argv[i], "-P")) password = argv[++i];
        else if (!strcmp(argv[i], "-f")) fp = argv[++i];
        else if (!strcmp(argv[i], "-j")) join = argv[++i];
        else if (!strcmp(argv[i], "-s")) send_n = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-l")) listen_s = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-d")) x.dump = fopen(argv[++i], "wb");
        else usage();
    }

    mumble_transport_t *tr = transport_openssl_new();
    mumble_udp_t *udp = use_udp ? udp_posix_new() : NULL;
    mumble_config_t cfg = {
        .host = host, .port = (uint16_t)port, .username = user, .password = password,
        .cert_sha256_hex = fp, .os = "host", .os_version = "cli",
        .now_ms = now_ms, .on_event = on_event, .user = &x,
        .log = on_log, .log_level = x.verbose ? 3 : 2,
    };
    mumble_client_t *c;
    if (mumble_client_create(&c, &cfg, tr, udp) != MUMBLE_OK) { fprintf(stderr, "create failed\n"); return 1; }
    if (mumble_client_connect(c) != MUMBLE_OK) { fprintf(stderr, "connect failed\n"); return 1; }

    if (!WAIT_UNTIL(mumble_client_state(c) == MUMBLE_READY, 10000)) {
        fprintf(stderr, "never became ready\n");
        return 1;
    }

    if (join) {
        int id = mumble_find_channel(c, join);
        if (id < 0) { fprintf(stderr, "no channel named \"%s\"\n", join); return 1; }
        if (mumble_client_channel(c) != id) {
            mumble_join_channel(c, (uint32_t)id);
            if (!WAIT_UNTIL(x.joined_channel == id, 5000) || x.denied) {
                fprintf(stderr, "join not confirmed\n");
                return 1;
            }
        }
        printf("in channel %d \"%s\"\n", id, mumble_channel_name(c, (uint32_t)id));
    }

    if (send_n > 0) {
        if (use_udp && !WAIT_UNTIL(mumble_client_udp(c), 4000)) fprintf(stderr, "udp never came up; sending over the tunnel\n");
        uint8_t payload[60];
        int64_t seq = 0;
        for (int i = 0; i < send_n; i++) {
            memset(payload, 0x5A, sizeof payload);
            payload[0] = 0xA5; payload[1] = (uint8_t)i;
            int r = mumble_send_voice(c, payload, sizeof payload, seq, i == send_n - 1);
            if (r != MUMBLE_OK) { fprintf(stderr, "send_voice failed: %d\n", r); return 1; }
            seq += 2;
            uint32_t t0 = now_ms();
            while (now_ms() - t0 < 20) mumble_client_poll(c, 5);
        }
        printf("sent %d voice packets\n", send_n);
    }

    if (listen_s > 0) {
        uint32_t t0 = now_ms();
        while (now_ms() - t0 < (uint32_t)listen_s * 1000 && mumble_client_state(c) == MUMBLE_READY)
            mumble_client_poll(c, 50);
        printf("voice packets received: %u (from %u sessions), %u via udp\n", x.voice_count, x.voice_session_count, x.voice_udp);
    }

    mumble_client_disconnect(c);
    mumble_client_destroy(c);
    transport_openssl_free(tr);
    udp_posix_free(udp);
    return 0;
}
