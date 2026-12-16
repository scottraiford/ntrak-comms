#include "station/station_bridge.h"
#include "contracts/station_config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(MUMBLE_VOICE_MAX <= AUDIO_MAX_ENCODED_BYTES, "a packet the client accepts must fit an audio_packet_t");

struct station_bridge {
    audio_packet_t             rx_pkt;          // scratch for received voice; not on the station task's stack
    station_core_t            *core;
    const mumble_transport_t  *tr;
    const mumble_udp_t        *udp;
    station_bridge_io_t        io;
    mumble_client_t           *client;
    bool                       up;
    char                       reject_reason[48];   // the server's words, from the Reject before the disconnect
};

static const char *lost_reason(station_bridge_t *b, int error)
{
    switch (error) {
    case MUMBLE_ERR_IO:       return "server unreachable";
    case MUMBLE_ERR_CERT:     return "server certificate mismatch";
    case MUMBLE_ERR_TIMEOUT:  return "server stopped answering";
    case MUMBLE_ERR_REJECTED: return b->reject_reason[0] ? b->reject_reason : "server rejected the station";
    case MUMBLE_OK:           return NULL;
    default:                  return "connection failed";
    }
}

static void push_channel_list(station_bridge_t *b)
{
    station_channel_t ch[STATION_CHANNELS_MAX];
    int n = 0;
    uint32_t id;
    for (int i = 0; n < STATION_CHANNELS_MAX && mumble_channel_at(b->client, i, &id) != NULL; i++) {
        if (!mumble_channel_path(b->client, id, ch[n].path, sizeof ch[n].path)) continue;   // a name not yet arrived
        n++;
    }
    station_core_on_channel_list(b->core, ch, n);
}

static void on_event(void *user, const mumble_event_t *ev)
{
    station_bridge_t *b = user;
    switch (ev->kind) {
    case MUMBLE_EVT_STATE:
        if (ev->state.state == MUMBLE_READY) { station_core_on_server_connected(b->core); push_channel_list(b); }
        else if (ev->state.state == MUMBLE_DISCONNECTED) { b->up = false; station_core_on_server_lost(b->core, ev->state.error, lost_reason(b, ev->state.error)); b->reject_reason[0] = 0; }
        break;
    case MUMBLE_EVT_REJECT:
        snprintf(b->reject_reason, sizeof b->reject_reason, "rejected: %s", ev->reject.reason[0] ? ev->reject.reason : "by the server");
        break;
    case MUMBLE_EVT_SERVER_SYNC:
        station_core_on_server_bandwidth(b->core, ev->sync.max_bandwidth);
        break;
    case MUMBLE_EVT_SELF_CHANNEL: {
        char path[64];
        station_core_on_self_channel(b->core, mumble_channel_path(b->client, ev->self_channel.channel, path, sizeof path) ? path : NULL);
        break;
    }
    case MUMBLE_EVT_CHANNEL:
    case MUMBLE_EVT_CHANNEL_REMOVED:
        if (mumble_client_state(b->client) == MUMBLE_READY) push_channel_list(b);   // channels change live
        break;
    case MUMBLE_EVT_PERMISSION_DENIED:
        station_core_on_join_denied(b->core);
        break;
    case MUMBLE_EVT_VOICE: {
        if (ev->voice.len > AUDIO_MAX_ENCODED_BYTES) break;     // cannot happen (static assert); never truncate
        audio_packet_t *pkt = &b->rx_pkt;
        pkt->session = ev->voice.session;
        pkt->sequence = (uint16_t)ev->voice.sequence;
        pkt->len = (uint16_t)ev->voice.len;
        pkt->last = ev->voice.last;
        memcpy(pkt->data, ev->voice.data, pkt->len);
        if (b->io.voice_rx) b->io.voice_rx(b->io.ctx, pkt);
        station_core_on_talker(b->core, ev->voice.last ? NULL : mumble_user_name(b->client, ev->voice.session));
        break;
    }
    default:
        break;
    }
}

station_bridge_t *station_bridge_create(station_core_t *core, const mumble_transport_t *tr,
                                        const mumble_udp_t *udp, const station_bridge_io_t *io)
{
    station_bridge_t *b = io->alloc ? io->alloc(sizeof *b) : calloc(1, sizeof *b);
    if (!b) return NULL;
    b->core = core; b->tr = tr; b->udp = udp; b->io = *io;
    return b;
}

void station_bridge_set_core(station_bridge_t *b, station_core_t *core) { b->core = core; }

void station_bridge_destroy(station_bridge_t *b)
{
    if (!b) return;
    if (b->client) mumble_client_destroy(b->client);
    free(b);
}

// The comma-joined list as the client's array of codes.
static int split_tokens(const char *list, const char **tok, char buf[][STATION_TOKEN_LEN + 1])
{
    int n = 0;
    while (n < STATION_TOKENS_MAX && station_tokens_get(list, n, buf[n], sizeof buf[n])) { tok[n] = buf[n]; n++; }
    return n;
}

void station_bridge_server_connect(void *ctx, const station_config_t *cfg)
{
    station_bridge_t *b = ctx;
    if (b->client) { mumble_client_destroy(b->client); b->client = NULL; }   // the configuration may have changed
    const char *tok[STATION_TOKENS_MAX];
    char tokbuf[STATION_TOKENS_MAX][STATION_TOKEN_LEN + 1];
    int ntok = split_tokens(cfg->access_tokens, tok, tokbuf);
    mumble_config_t mc = {
        .host = cfg->host, .port = cfg->port, .username = cfg->name,     // a found server's address, filled in by the core
        .tokens = tok, .n_tokens = ntok,
        .cert_sha256_hex = cfg->cert_fp[0] ? cfg->cert_fp : NULL,
        .os = "ntrak-comms", .os_version = "station",
        .now_ms = b->io.now_ms, .on_event = on_event, .user = b,
        .log = b->io.log, .log_level = b->io.log_level,
    };
    int r = mumble_client_create(&b->client, &mc, b->tr, b->udp);
    if (r != MUMBLE_OK) { station_core_on_server_lost(b->core, r, lost_reason(b, r)); return; }
    r = mumble_client_connect(b->client);
    if (r != MUMBLE_OK) { station_core_on_server_lost(b->core, r, lost_reason(b, r)); return; }
    b->up = true;
}

void station_bridge_server_disconnect(void *ctx)
{
    station_bridge_t *b = ctx;
    if (b->client) mumble_client_disconnect(b->client);
    b->up = false;
}

void station_bridge_server_join(void *ctx, const char *channel)
{
    station_bridge_t *b = ctx;
    int id = b->client ? mumble_find_channel_path(b->client, channel) : -1;
    if (id < 0 || mumble_join_channel(b->client, (uint32_t)id) != MUMBLE_OK) station_core_on_join_denied(b->core);
}

void station_bridge_server_tokens(void *ctx, const char *tokens)
{
    station_bridge_t *b = ctx;
    if (!b->client) return;                                  // the next connection signs in with them
    const char *tok[STATION_TOKENS_MAX];
    char buf[STATION_TOKENS_MAX][STATION_TOKEN_LEN + 1];
    int n = split_tokens(tokens, tok, buf);
    mumble_set_tokens(b->client, tok, n);                    // a failed send closes the connection, which reports itself
}

void station_bridge_resolve_channels(void *ctx, const station_config_t *cfg)
{
    station_bridge_t *b = ctx;
    bool avail[STATION_BUTTONS];
    for (int i = 0; i < STATION_BUTTONS; i++)
        avail[i] = b->client && cfg->buttons[i].channel[0] && mumble_find_channel_path(b->client, cfg->buttons[i].channel) >= 0;
    station_core_on_channels(b->core, avail);
}

bool station_bridge_poll(station_bridge_t *b, uint32_t timeout_ms)
{
    if (!b->up || !b->client) return false;
    mumble_client_poll(b->client, timeout_ms);
    return b->up;
}

bool station_bridge_connected(const station_bridge_t *b) { return b->up; }

void station_bridge_send_voice(station_bridge_t *b, const audio_packet_t *pkt)
{
    if (!b->up || !b->client) return;
    if (station_core_snapshot(b->core)->state != STATION_STATE_READY) return;
    // The pipeline emits its terminator packet after the mic is muted; it must
    // still go out, or the far end's decoder slot lingers until it times out.
    if (!station_core_mic_open(b->core) && !pkt->last) return;
    mumble_send_voice(b->client, pkt->data, pkt->len, pkt->sequence, pkt->last);
}
