#include "mumble/mumble.h"
#include "mumble_wire/crypt.h"
#include "mumble_wire/mvarint.h"
#include "mumble_wire/pb.h"
#include "mumble_wire/wire.h"
#include "proto.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RX_CAP          8192          // one control message; larger ones are skipped
#define TX_CAP          (6 + MUMBLE_VOICE_MAX + 24)
#define MAX_CHANNELS    32
#define MAX_USERS       32
#define CLIENT_VERSION  0x010204u     // 1.2.4 - see docs/protocol.md
#define CLIENT_RELEASE  "ntrak-comms"
#define UDP_TIMEOUT_MS  10000         // no datagram in this long: back to the tunnel
#define UDP_RESYNC_MS   5000

typedef struct { bool used; uint32_t id, parent; char name[MUMBLE_NAME_MAX]; } channel_t;
typedef struct { bool used; uint32_t session, channel; char name[MUMBLE_NAME_MAX]; } user_t;

struct mumble_client {
    mumble_config_t cfg;
    char host[MUMBLE_HOST_MAX], username[MUMBLE_NAME_MAX], password[MUMBLE_PASS_MAX];
    char fp_hex[65], os[32], os_version[32];
    char tokens[MUMBLE_TOKENS_MAX][MUMBLE_TOKEN_MAX];
    int  n_tokens;
    bool tokens_pending;              // changed while signing in: sent once READY
    uint16_t port;
    const mumble_transport_t *tr;
    const mumble_udp_t *udp;
    mumble_crypt_t crypt;
    bool     udp_open, udp_up;
    uint32_t last_udp_rx_ms, last_udp_ping_ms, last_resync_ms;
    uint32_t udp_bad;
    uint8_t  udp_buf[6 + MUMBLE_VOICE_MAX + 32];

    mumble_state_t state;
    uint8_t  rx[RX_CAP];
    size_t   rx_len;
    size_t   skip;                    // bytes of an oversized frame still to discard
    uint8_t  tx[TX_CAP];              // 6-byte frame header + payload

    uint32_t session;
    int      self_channel;
    bool     opus;
    uint32_t max_bandwidth;
    char     welcome[MUMBLE_WELCOME_MAX];
    uint32_t last_rx_ms, last_ping_ms;

    channel_t channels[MAX_CHANNELS];
    user_t    users[MAX_USERS];
};

// ---------------------------------------------------------------- logging

static void logf_(mumble_client_t *c, int level, const char *fmt, ...)
{
    if (!c->cfg.log || level > c->cfg.log_level) return;
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    c->cfg.log(c->cfg.user, level, buf);
}
#define LOGE(c, ...) logf_(c, 0, __VA_ARGS__)
#define LOGW(c, ...) logf_(c, 1, __VA_ARGS__)
#define LOGI(c, ...) logf_(c, 2, __VA_ARGS__)
#define LOGD(c, ...) logf_(c, 3, __VA_ARGS__)

// ---------------------------------------------------------------- tables

static channel_t *channel_find(mumble_client_t *c, uint32_t id)
{
    for (int i = 0; i < MAX_CHANNELS; i++)
        if (c->channels[i].used && c->channels[i].id == id) return &c->channels[i];
    return NULL;
}

static channel_t *channel_get_or_add(mumble_client_t *c, uint32_t id)
{
    channel_t *ch = channel_find(c, id);
    if (ch) return ch;
    for (int i = 0; i < MAX_CHANNELS; i++) {
        if (!c->channels[i].used) {
            ch = &c->channels[i];
            memset(ch, 0, sizeof *ch);
            ch->used = true; ch->id = id;
            return ch;
        }
    }
    return NULL;
}

static user_t *user_find(mumble_client_t *c, uint32_t session)
{
    for (int i = 0; i < MAX_USERS; i++)
        if (c->users[i].used && c->users[i].session == session) return &c->users[i];
    return NULL;
}

static user_t *user_get_or_add(mumble_client_t *c, uint32_t session)
{
    user_t *u = user_find(c, session);
    if (u) return u;
    for (int i = 0; i < MAX_USERS; i++) {
        if (!c->users[i].used) {
            u = &c->users[i];
            memset(u, 0, sizeof *u);
            u->used = true; u->session = session;
            return u;
        }
    }
    return NULL;
}

static void reset_session(mumble_client_t *c)
{
    memset(c->channels, 0, sizeof c->channels);
    memset(c->users, 0, sizeof c->users);
    c->rx_len = 0; c->skip = 0;
    c->session = 0; c->self_channel = -1; c->opus = false;
    c->welcome[0] = 0;
    c->tokens_pending = false;                        // the next Authenticate carries the current list
    if (c->udp_open) { c->udp->close(c->udp->ctx); c->udp_open = false; }
    c->udp_up = false; c->udp_bad = 0;
    memset(&c->crypt, 0, sizeof c->crypt);
}

// ---------------------------------------------------------------- events, state

static void emit(mumble_client_t *c, const mumble_event_t *ev)
{
    if (c->cfg.on_event) c->cfg.on_event(c->cfg.user, ev);
}

static void set_state(mumble_client_t *c, mumble_state_t st, int error)
{
    if (c->state == st && error == MUMBLE_OK) return;
    c->state = st;
    mumble_event_t ev = { .kind = MUMBLE_EVT_STATE };
    ev.state.state = st; ev.state.error = error;
    emit(c, &ev);
}

static void fail(mumble_client_t *c, int error)
{
    c->tr->close(c->tr->ctx);
    reset_session(c);
    set_state(c, MUMBLE_DISCONNECTED, error);
}

// ---------------------------------------------------------------- framing

// Payload is already at tx + 6; prepends the 2-byte type and 4-byte length.
static int send_tx(mumble_client_t *c, uint16_t type, size_t len)
{
    c->tx[0] = (uint8_t)(type >> 8); c->tx[1] = (uint8_t)type;
    c->tx[2] = (uint8_t)(len >> 24); c->tx[3] = (uint8_t)(len >> 16);
    c->tx[4] = (uint8_t)(len >> 8);  c->tx[5] = (uint8_t)len;
    if (c->tr->write(c->tr->ctx, c->tx, 6 + len) < 0) {
        LOGW(c, "write failed (type %u, %zu bytes)", type, len);
        fail(c, MUMBLE_ERR_IO);
        return MUMBLE_ERR_IO;
    }
    return MUMBLE_OK;
}

// A later Authenticate with only the access tokens: servers take it as the whole list.
static int send_tokens(mumble_client_t *c)
{
    c->tokens_pending = false;
    size_t n = proto_encode_authenticate(c->tx + 6, TX_CAP - 6, NULL, NULL, c->tokens, c->n_tokens, false);
    if (!n && c->n_tokens) return MUMBLE_ERR_NOMEM;               // an empty list is an empty message
    LOGI(c, "sending %d access tokens", c->n_tokens);
    return send_tx(c, MT_AUTHENTICATE, n);
}

static int send_ping(mumble_client_t *c)
{
    size_t n = proto_encode_ping(c->tx + 6, TX_CAP - 6, c->cfg.now_ms());
    return n ? send_tx(c, MT_PING, n) : MUMBLE_ERR_NOMEM;
}

static void udp_start(mumble_client_t *c);

// ---------------------------------------------------------------- voice in

static void handle_voice(mumble_client_t *c, const uint8_t *p, size_t n, bool via_udp)
{
    if (n < 1) return;
    uint8_t type = p[0] >> 5, target = p[0] & 0x1f;
    if (type == VOICE_PING) return;
    if (type != VOICE_OPUS) { LOGD(c, "ignoring voice type %u", type); return; }

    size_t pos = 1, k;
    int64_t session, sequence, hdr;
    if (!(k = mvarint_decode(p + pos, n - pos, &session))) goto bad;
    pos += k;
    if (!(k = mvarint_decode(p + pos, n - pos, &sequence))) goto bad;
    pos += k;
    if (!(k = mvarint_decode(p + pos, n - pos, &hdr))) goto bad;
    pos += k;
    size_t len = (size_t)(hdr & VOICE_LEN_MASK);
    if (pos + len > n) goto bad;

    mumble_event_t ev = { .kind = MUMBLE_EVT_VOICE };
    ev.voice.session = (uint32_t)session;
    ev.voice.sequence = sequence;
    ev.voice.target = target;
    ev.voice.data = p + pos;
    ev.voice.len = len;
    ev.voice.last = (hdr & VOICE_LAST_BIT) != 0;
    ev.voice.udp = via_udp;
    emit(c, &ev);                     // trailing bytes, if any, are positional audio
    return;
bad:
    LOGW(c, "malformed voice packet (%zu bytes)", n);
}

// ---------------------------------------------------------------- control in

static void handle_message(mumble_client_t *c, uint16_t type, const uint8_t *p, size_t n)
{
    mumble_event_t ev;
    switch (type) {
    case MT_VERSION: {
        proto_version_t m;
        if (proto_decode_version(p, n, &m))
            LOGI(c, "server %u.%u.%u (%s)", m.version >> 16, (m.version >> 8) & 0xff,
                 m.version & 0xff, m.release);
        break;
    }
    case MT_REJECT: {
        proto_reject_t m;
        if (!proto_decode_reject(p, n, &m)) m.type = 0, m.reason[0] = 0;
        LOGE(c, "rejected: type %u (%s)", m.type, m.reason);
        ev.kind = MUMBLE_EVT_REJECT; ev.reject.type = m.type; ev.reject.reason = m.reason;
        emit(c, &ev);
        fail(c, MUMBLE_ERR_REJECTED);
        break;
    }
    case MT_CRYPTSETUP: {
        proto_cryptsetup_t m;
        if (!proto_decode_cryptsetup(p, n, &m)) break;
        if (m.has_key && m.has_client_nonce && m.has_server_nonce) {
            mumble_crypt_init(&c->crypt, m.key, m.client_nonce, m.server_nonce);
            udp_start(c);
        } else if (m.has_server_nonce) {
            mumble_crypt_set_decrypt_iv(&c->crypt, m.server_nonce);      // resync reply
            c->udp_bad = 0;
        } else if (c->crypt.ready) {
            // The server asks for our nonce.
            size_t k = proto_encode_cryptsetup(c->tx + 6, TX_CAP - 6, c->crypt.encrypt_iv);
            if (k) send_tx(c, MT_CRYPTSETUP, k);
        }
        break;
    }
    case MT_CODECVERSION: {
        proto_codecversion_t m;
        if (!proto_decode_codecversion(p, n, &m)) break;
        c->opus = m.opus;
        if (!m.opus) LOGW(c, "server did not select Opus; voice unavailable");
        ev.kind = MUMBLE_EVT_CODEC; ev.codec.opus = m.opus;
        emit(c, &ev);
        break;
    }
    case MT_CHANNELSTATE: {
        proto_channelstate_t m;
        if (!proto_decode_channelstate(p, n, &m)) { LOGW(c, "bad ChannelState"); break; }
        channel_t *ch = channel_get_or_add(c, m.channel_id);
        if (!ch) { LOGW(c, "channel table full, dropping %u", m.channel_id); break; }
        if (m.has_parent) ch->parent = m.parent;
        if (m.has_name) strncpy(ch->name, m.name, sizeof ch->name - 1);
        ev.kind = MUMBLE_EVT_CHANNEL;
        ev.channel.id = ch->id; ev.channel.parent = ch->parent; ev.channel.name = ch->name;
        emit(c, &ev);
        break;
    }
    case MT_CHANNELREMOVE: {
        proto_channelremove_t m;
        if (!proto_decode_channelremove(p, n, &m)) break;
        channel_t *ch = channel_find(c, m.channel_id);
        if (ch) ch->used = false;
        ev.kind = MUMBLE_EVT_CHANNEL_REMOVED; ev.channel_removed.id = m.channel_id;
        emit(c, &ev);
        break;
    }
    case MT_USERSTATE: {
        proto_userstate_t m;
        if (!proto_decode_userstate(p, n, &m)) { LOGW(c, "bad UserState"); break; }
        user_t *u = user_get_or_add(c, m.session);
        if (!u) { LOGW(c, "user table full, dropping %u", m.session); break; }
        if (m.has_name) strncpy(u->name, m.name, sizeof u->name - 1);
        if (m.has_channel) u->channel = m.channel_id;
        ev.kind = MUMBLE_EVT_USER;
        ev.user.session = u->session; ev.user.channel = u->channel; ev.user.name = u->name;
        emit(c, &ev);
        if (c->state == MUMBLE_READY && m.session == c->session && m.has_channel) {
            c->self_channel = (int)m.channel_id;
            ev.kind = MUMBLE_EVT_SELF_CHANNEL; ev.self_channel.channel = m.channel_id;
            emit(c, &ev);
        }
        break;
    }
    case MT_USERREMOVE: {
        proto_userremove_t m;
        if (!proto_decode_userremove(p, n, &m)) break;
        user_t *u = user_find(c, m.session);
        if (u) u->used = false;
        ev.kind = MUMBLE_EVT_USER_REMOVED; ev.user_removed.session = m.session;
        emit(c, &ev);
        break;
    }
    case MT_SERVERSYNC: {
        proto_serversync_t m;
        if (!proto_decode_serversync(p, n, &m) || !m.has_session) {
            LOGE(c, "bad ServerSync");
            fail(c, MUMBLE_ERR_PROTO);
            break;
        }
        c->session = m.session;
        c->max_bandwidth = m.max_bandwidth;
        strncpy(c->welcome, m.welcome, sizeof c->welcome - 1);
        // Our own UserState arrived before we knew our session id.
        user_t *me = user_find(c, c->session);
        c->self_channel = me ? (int)me->channel : -1;
        LOGI(c, "synced: session %u, channel %d, opus %d", c->session, c->self_channel, c->opus);
        ev.kind = MUMBLE_EVT_SERVER_SYNC;
        ev.sync.session = c->session; ev.sync.max_bandwidth = c->max_bandwidth; ev.sync.welcome = c->welcome;
        emit(c, &ev);
        set_state(c, MUMBLE_READY, MUMBLE_OK);
        if (c->self_channel >= 0) {
            ev.kind = MUMBLE_EVT_SELF_CHANNEL; ev.self_channel.channel = (uint32_t)c->self_channel;
            emit(c, &ev);
        }
        if (c->tokens_pending && c->state == MUMBLE_READY) send_tokens(c);
        break;
    }
    case MT_PERMISSIONDENIED: {
        proto_permissiondenied_t m;
        if (!proto_decode_permissiondenied(p, n, &m)) break;
        LOGW(c, "permission denied: type %u channel %u (%s)", m.type, m.channel_id, m.reason);
        ev.kind = MUMBLE_EVT_PERMISSION_DENIED;
        ev.denied.type = m.type; ev.denied.channel = m.channel_id; ev.denied.reason = m.reason;
        emit(c, &ev);
        break;
    }
    case MT_TEXTMESSAGE: {
        proto_textmessage_t m;
        if (!proto_decode_textmessage(p, n, &m)) break;
        ev.kind = MUMBLE_EVT_TEXT; ev.text.actor = m.actor; ev.text.text = m.message;
        emit(c, &ev);
        break;
    }
    case MT_UDPTUNNEL:
        handle_voice(c, p, n, false);
        break;
    case MT_PING:
        break;
    default:
        LOGD(c, "ignoring message type %u (%zu bytes)", type, n);
        break;
    }
}

// ---------------------------------------------------------------- UDP voice path

static void udp_set_up(mumble_client_t *c, bool up)
{
    if (c->udp_up == up) return;
    c->udp_up = up;
    LOGI(c, up ? "voice over UDP" : "voice over the TCP tunnel");
    mumble_event_t ev = { .kind = MUMBLE_EVT_UDP };
    ev.udp.up = up;
    emit(c, &ev);
}

static void udp_send_plain(mumble_client_t *c, const uint8_t *plain, size_t len)
{
    uint8_t *enc = c->udp_buf;
    if (len + 4 > sizeof c->udp_buf) return;
    mumble_crypt_encrypt(&c->crypt, plain, len, enc);
    if (c->udp->send(c->udp->ctx, enc, len + 4) < 0) LOGD(c, "udp send failed");
}

static void udp_ping(mumble_client_t *c)
{
    uint8_t p[12];
    size_t n = 1;
    p[0] = UDP_PING;
    n += mvarint_encode(p + n, sizeof p - n, (int64_t)c->cfg.now_ms());
    udp_send_plain(c, p, n);
    c->last_udp_ping_ms = c->cfg.now_ms();
}

static void udp_start(mumble_client_t *c)
{
    if (!c->udp || !c->crypt.ready) return;
    if (!c->udp_open) {
        if (c->udp->open(c->udp->ctx, c->host, c->port) < 0) { LOGW(c, "udp open failed; tunnel only"); return; }
        c->udp_open = true;
    }
    c->last_udp_rx_ms = c->cfg.now_ms();
    udp_ping(c);
}

static void udp_poll(mumble_client_t *c, uint32_t now)
{
    if (!c->udp_open) return;
    uint8_t in[sizeof c->udp_buf], plain[sizeof c->udp_buf];
    int n;
    while ((n = c->udp->recv(c->udp->ctx, in, sizeof in)) > 0) {
        if (!mumble_crypt_decrypt(&c->crypt, in, (size_t)n, plain)) {
            if (++c->udp_bad >= 8 && (uint32_t)(now - c->last_resync_ms) > UDP_RESYNC_MS) {
                LOGW(c, "udp decrypt failures; requesting resync");
                size_t k = proto_encode_cryptsetup(c->tx + 6, TX_CAP - 6, NULL);
                if (k) send_tx(c, MT_CRYPTSETUP, k);
                if (c->state == MUMBLE_DISCONNECTED) return;      // the write failed and tore the session down
                c->last_resync_ms = now;
                c->udp_bad = 0;
            }
            continue;
        }
        c->udp_bad = 0;
        c->last_udp_rx_ms = now;
        udp_set_up(c, true);
        if ((plain[0] >> 5) == VOICE_PING) continue;              // our ping, echoed
        handle_voice(c, plain, (size_t)n - 4, true);
    }
    if (!c->udp_open) return;                                // closed by a failure inside the loop
    if ((uint32_t)(now - c->last_udp_ping_ms) >= c->cfg.ping_interval_ms) udp_ping(c);
    if (c->udp_up && (uint32_t)(now - c->last_udp_rx_ms) > UDP_TIMEOUT_MS) udp_set_up(c, false);
}

// Dispatches every complete frame in rx, compacts the remainder.
static int process_rx(mumble_client_t *c)
{
    size_t off = 0;
    while (c->state != MUMBLE_DISCONNECTED) {
        if (c->skip) {
            size_t avail = c->rx_len - off;
            size_t n = avail < c->skip ? avail : c->skip;
            off += n; c->skip -= n;
            if (c->skip) break;
        }
        if (c->rx_len - off < 6) break;
        const uint8_t *h = c->rx + off;
        uint16_t type = (uint16_t)((h[0] << 8) | h[1]);
        uint32_t len = ((uint32_t)h[2] << 24) | ((uint32_t)h[3] << 16) | ((uint32_t)h[4] << 8) | h[5];
        if (len > RX_CAP - 6) {
            LOGW(c, "skipping oversized message type %u (%u bytes)", type, len);
            off += 6; c->skip = len;
            continue;
        }
        if (c->rx_len - off < 6 + len) break;
        handle_message(c, type, h + 6, len);
        off += 6 + len;
    }
    if (c->state == MUMBLE_DISCONNECTED) return MUMBLE_ERR_STATE;
    memmove(c->rx, c->rx + off, c->rx_len - off);
    c->rx_len -= off;
    return MUMBLE_OK;
}

// ---------------------------------------------------------------- pinning

static int hexval(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

static bool fingerprint_matches(const uint8_t *fp, const char *hex)
{
    for (int i = 0; i < 32; i++) {
        int hi = hexval(hex[2 * i]), lo = hexval(hex[2 * i + 1]);
        if (hi < 0 || lo < 0 || fp[i] != (uint8_t)((hi << 4) | lo)) return false;
    }
    return hex[64] == 0;
}

// ---------------------------------------------------------------- public API

static void copy_str(char *dst, size_t cap, const char *src)
{
    if (!src) { dst[0] = 0; return; }
    strncpy(dst, src, cap - 1);
    dst[cap - 1] = 0;
}

static void store_tokens(mumble_client_t *c, const char *const *tokens, int n)
{
    c->n_tokens = 0;
    for (int i = 0; tokens && i < n && c->n_tokens < MUMBLE_TOKENS_MAX; i++)
        if (tokens[i] && tokens[i][0] && strlen(tokens[i]) < MUMBLE_TOKEN_MAX) copy_str(c->tokens[c->n_tokens++], MUMBLE_TOKEN_MAX, tokens[i]);
}

int mumble_client_create(mumble_client_t **out, const mumble_config_t *cfg,
                         const mumble_transport_t *transport, const mumble_udp_t *udp)
{
    if (!out || !cfg || !transport || !cfg->host || !cfg->username || !cfg->now_ms)
        return MUMBLE_ERR_ARG;
    if (cfg->cert_sha256_hex && strlen(cfg->cert_sha256_hex) != 64) return MUMBLE_ERR_ARG;
    mumble_client_t *c = calloc(1, sizeof *c);
    if (!c) return MUMBLE_ERR_NOMEM;
    c->cfg = *cfg;
    c->tr = transport;
    c->udp = udp;
    copy_str(c->host, sizeof c->host, cfg->host);
    copy_str(c->username, sizeof c->username, cfg->username);
    copy_str(c->password, sizeof c->password, cfg->password);
    copy_str(c->fp_hex, sizeof c->fp_hex, cfg->cert_sha256_hex);
    copy_str(c->os, sizeof c->os, cfg->os ? cfg->os : "unknown");
    copy_str(c->os_version, sizeof c->os_version, cfg->os_version ? cfg->os_version : "");
    c->port = cfg->port ? cfg->port : 64738;
    store_tokens(c, cfg->tokens, cfg->n_tokens);
    if (!c->cfg.ping_interval_ms) c->cfg.ping_interval_ms = 5000;
    if (!c->cfg.liveness_ms) c->cfg.liveness_ms = 30000;
    c->self_channel = -1;
    *out = c;
    return MUMBLE_OK;
}

void mumble_client_destroy(mumble_client_t *c)
{
    if (!c) return;
    if (c->state != MUMBLE_DISCONNECTED) c->tr->close(c->tr->ctx);
    free(c);
}

int mumble_client_connect(mumble_client_t *c)
{
    if (c->state != MUMBLE_DISCONNECTED) return MUMBLE_ERR_STATE;
    reset_session(c);
    set_state(c, MUMBLE_CONNECTING, MUMBLE_OK);
    LOGI(c, "connecting to %s:%u as %s", c->host, c->port, c->username);

    if (c->tr->connect(c->tr->ctx, c->host, c->port) < 0) {
        LOGW(c, "transport connect failed");
        set_state(c, MUMBLE_DISCONNECTED, MUMBLE_ERR_IO);
        return MUMBLE_ERR_IO;
    }
    if (c->fp_hex[0]) {
        const uint8_t *fp = c->tr->peer_cert_sha256 ? c->tr->peer_cert_sha256(c->tr->ctx) : NULL;
        if (!fp || !fingerprint_matches(fp, c->fp_hex)) {
            LOGE(c, "server certificate does not match the pinned fingerprint");
            fail(c, MUMBLE_ERR_CERT);
            return MUMBLE_ERR_CERT;
        }
    }

    size_t n = proto_encode_version(c->tx + 6, TX_CAP - 6, CLIENT_VERSION, CLIENT_RELEASE,
                                    c->os, c->os_version);
    if (!n) { fail(c, MUMBLE_ERR_NOMEM); return MUMBLE_ERR_NOMEM; }
    int r = send_tx(c, MT_VERSION, n);
    if (r) return r;

    n = proto_encode_authenticate(c->tx + 6, TX_CAP - 6, c->username, c->password, c->tokens, c->n_tokens, true);
    if (!n) { fail(c, MUMBLE_ERR_NOMEM); return MUMBLE_ERR_NOMEM; }
    r = send_tx(c, MT_AUTHENTICATE, n);
    if (r) return r;

    c->last_rx_ms = c->last_ping_ms = c->cfg.now_ms();
    set_state(c, MUMBLE_AUTHENTICATING, MUMBLE_OK);
    return MUMBLE_OK;
}

void mumble_client_disconnect(mumble_client_t *c)
{
    if (c->state == MUMBLE_DISCONNECTED) return;
    c->tr->close(c->tr->ctx);
    reset_session(c);
    set_state(c, MUMBLE_DISCONNECTED, MUMBLE_OK);
}

int mumble_client_poll(mumble_client_t *c, uint32_t timeout_ms)
{
    if (c->state != MUMBLE_AUTHENTICATING && c->state != MUMBLE_READY) return MUMBLE_ERR_STATE;

    size_t room = RX_CAP - c->rx_len;
    int n = c->tr->read(c->tr->ctx, c->rx + c->rx_len, room, timeout_ms);
    if (n < 0) {
        LOGW(c, "connection closed");
        fail(c, MUMBLE_ERR_IO);
        return MUMBLE_ERR_IO;
    }
    uint32_t now = c->cfg.now_ms();
    if (n > 0) {
        c->rx_len += (size_t)n;
        c->last_rx_ms = now;
        int r = process_rx(c);
        if (r) return r;
    }
    if (c->state == MUMBLE_READY || c->state == MUMBLE_AUTHENTICATING) udp_poll(c, now);
    if (c->state == MUMBLE_DISCONNECTED) return MUMBLE_ERR_STATE;
    if (now - c->last_ping_ms >= c->cfg.ping_interval_ms) {
        c->last_ping_ms = now;
        int r = send_ping(c);
        if (r) return r;
    }
    if (now - c->last_rx_ms > c->cfg.liveness_ms) {
        LOGW(c, "no data from server for %u ms", c->cfg.liveness_ms);
        fail(c, MUMBLE_ERR_TIMEOUT);
        return MUMBLE_ERR_TIMEOUT;
    }
    return MUMBLE_OK;
}

mumble_state_t mumble_client_state(const mumble_client_t *c)   { return c->state; }
uint32_t       mumble_client_session(const mumble_client_t *c) { return c->session; }
int            mumble_client_channel(const mumble_client_t *c) { return c->self_channel; }
bool           mumble_client_opus(const mumble_client_t *c)    { return c->opus; }
bool           mumble_client_udp(const mumble_client_t *c)     { return c->udp_up; }

int mumble_find_channel(const mumble_client_t *c, const char *name)
{
    for (int i = 0; i < MAX_CHANNELS; i++)
        if (c->channels[i].used && strcmp(c->channels[i].name, name) == 0)
            return (int)c->channels[i].id;
    return -1;
}

const char *mumble_channel_name(const mumble_client_t *c, uint32_t id)
{
    const channel_t *ch = channel_find((mumble_client_t *)c, id);
    return ch ? ch->name : NULL;
}

int mumble_channel_count(const mumble_client_t *c)
{
    int n = 0;
    for (int i = 0; i < MAX_CHANNELS; i++) if (c->channels[i].used) n++;
    return n;
}

const char *mumble_channel_at(const mumble_client_t *c, int index, uint32_t *id)
{
    for (int i = 0; i < MAX_CHANNELS; i++) {
        if (!c->channels[i].used) continue;
        if (index-- == 0) { if (id) *id = c->channels[i].id; return c->channels[i].name; }
    }
    return NULL;
}

bool mumble_channel_path(const mumble_client_t *c, uint32_t id, char *buf, size_t cap)
{
    if (cap == 0) return false;
    if (id == 0) { snprintf(buf, cap, "/"); return true; }
    // Walk up to the root collecting names, then emit them in order.
    const char *parts[16];
    int n = 0;
    uint32_t cur = id;
    for (int guard = 0; guard < 16 && cur != 0; guard++) {
        const channel_t *ch = channel_find((mumble_client_t *)c, cur);
        if (!ch) return false;
        parts[n++] = ch->name;
        cur = ch->parent;
    }
    size_t o = 0;
    for (int i = n - 1; i >= 0; i--) {
        int w = snprintf(buf + o, cap - o, "%s%s", parts[i], i ? "/" : "");
        if (w < 0 || (size_t)w >= cap - o) return false;
        o += (size_t)w;
    }
    return true;
}

int mumble_find_channel_path(const mumble_client_t *c, const char *path)
{
    if (!path || !path[0]) return -1;
    if (!strcmp(path, "/")) return 0;
    char buf[128];
    for (int i = 0; i < MAX_CHANNELS; i++)
        if (c->channels[i].used && mumble_channel_path(c, c->channels[i].id, buf, sizeof buf) && !strcmp(buf, path))
            return (int)c->channels[i].id;
    if (strchr(path, '/')) return -1;
    return mumble_find_channel(c, path);              // a bare name, anywhere
}

const char *mumble_user_name(const mumble_client_t *c, uint32_t session)
{
    const user_t *u = user_find((mumble_client_t *)c, session);
    return u ? u->name : NULL;
}

int mumble_join_channel(mumble_client_t *c, uint32_t channel_id)
{
    if (c->state != MUMBLE_READY) return MUMBLE_ERR_STATE;
    size_t n = proto_encode_userstate_move(c->tx + 6, TX_CAP - 6, c->session, channel_id);
    if (!n) return MUMBLE_ERR_NOMEM;
    LOGI(c, "joining channel %u", channel_id);
    return send_tx(c, MT_USERSTATE, n);
}

int mumble_send_voice(mumble_client_t *c, const uint8_t *opus, size_t len,
                      int64_t sequence, bool last)
{
    if (c->state != MUMBLE_READY) return MUMBLE_ERR_STATE;
    if (!opus || len == 0 || len > MUMBLE_VOICE_MAX) return MUMBLE_ERR_ARG;
    uint8_t *b = c->tx + 6;
    size_t cap = TX_CAP - 6, n = 0, k;
    b[n++] = (uint8_t)(VOICE_OPUS << 5);          // target 0: normal talking
    if (!(k = mvarint_encode(b + n, cap - n, sequence))) return MUMBLE_ERR_NOMEM;
    n += k;
    if (!(k = mvarint_encode(b + n, cap - n, (int64_t)(len | (last ? VOICE_LAST_BIT : 0)))))
        return MUMBLE_ERR_NOMEM;
    n += k;
    memcpy(b + n, opus, len);
    n += len;
    if (c->udp_up) { udp_send_plain(c, b, n); return MUMBLE_OK; }
    return send_tx(c, MT_UDPTUNNEL, n);
}

int mumble_set_tokens(mumble_client_t *c, const char *const *tokens, int n)
{
    if (!c) return MUMBLE_ERR_ARG;
    store_tokens(c, tokens, n);
    if (c->state == MUMBLE_READY) return send_tokens(c);
    if (c->state == MUMBLE_AUTHENTICATING) c->tokens_pending = true;   // the Authenticate already sent had the old list
    return MUMBLE_OK;
}
