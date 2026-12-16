#include "server_core/server.h"
#include "msg.h"
#include "mumble_wire/crypt.h"
#include "mumble_wire/discovery.h"
#include "mumble_wire/mvarint.h"
#include "mumble_wire/pb.h"
#include "mumble_wire/wire.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RELEASE          "ntrak-server"
#define LOBBY_ID         1
#define VOICE_MAX        (MUMBLE_FRAME_HDR + SRV_MSG_MAX)
#define TALK_IDLE_MS     500          // no voice for this long ends a transmission without its last bit
#define SLOTS_EXTRA      4            // connections beyond max_users, so a full server can say so

typedef struct {
    bool     used;
    char     name[SRV_NAME_MAX];
    char     token[SRV_TOKEN_MAX];    // empty: open to all
    uint32_t token_hash;
    uint32_t parent;
} chan_t;

typedef struct {
    bool       used, authed, closing, udp_ok, has_udp, talking, self_mute, self_deaf;
    bool       admin;                 // presented the admin password when it joined
    int        conn;
    uint32_t   session;
    uint32_t   channel;
    char       name[SRV_NAME_MAX];
    uint32_t   token_hash[SRV_USER_TOKENS];          // its access tokens (msg_token_hash)
    int        n_tokens;
    srv_addr_t tcp_addr, udp_addr;
    mumble_crypt_t crypt;
    uint32_t   last_rx, last_voice;
    uint32_t   version;
    // the control stream, reassembled: a message wholly inside one chunk is
    // handled in place; one split across chunks is gathered into `body`
    uint8_t    hdr[MUMBLE_FRAME_HDR];
    uint8_t    hdr_n;
    uint16_t   type;
    uint32_t   body_len, body_n;
    uint8_t   *body;
    bool       skip;
} user_t;

struct srv {
    srv_cfg_t  cfg;
    srv_ops_t  ops;
    chan_t     ch[SRV_CHANNELS_MAX];      // by id; unused slots are channels removed or never made
    uint32_t   monitor;               // the monitored channels, a bit per id
    bool       broadcast;             // voice in a monitored channel also goes to everyone (srv_set_broadcast)
    user_t   **u;                     // slots, allocated as connections arrive
    int        n_slots;
    uint32_t   next_session;
    uint8_t    tx[MUMBLE_FRAME_HDR + SRV_MSG_MAX];      // one framed control message
    uint8_t    voice[VOICE_MAX];                        // a voice packet, as sent on
    uint8_t    sealed[VOICE_MAX + 4];                   // ... and encrypted
    uint8_t    plain[VOICE_MAX];                        // a datagram, decrypted
};

// ---------------------------------------------------------------- plumbing

static bool ch_ok(const srv_t *s, uint32_t id) { return id < SRV_CHANNELS_MAX && s->ch[id].used; }

static void logf_(srv_t *s, int level, const char *fmt, ...)
{
    if (!s->ops.log || level > s->cfg.log_level) return;
    char buf[160];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    s->ops.log(s->ops.ctx, level, buf);
}
#define LOGE(s, ...) logf_(s, 0, __VA_ARGS__)
#define LOGW(s, ...) logf_(s, 1, __VA_ARGS__)
#define LOGI(s, ...) logf_(s, 2, __VA_ARGS__)
#define LOGD(s, ...) logf_(s, 3, __VA_ARGS__)

static uint32_t now(srv_t *s) { return s->ops.now_ms(s->ops.ctx); }

static void emit(srv_t *s, srv_evt_kind_t kind, const user_t *u, const char *reason)
{
    if (!s->ops.event) return;
    char path[2 * SRV_NAME_MAX];
    if (!srv_channel_path(s, u->channel, path, sizeof path)) path[0] = 0;
    srv_event_t ev = { .kind = kind, .session = u->session, .name = u->name, .channel = path, .reason = reason, .admin = u->admin };
    s->ops.event(s->ops.ctx, &ev);
}

static void kick(srv_t *s, user_t *u)
{
    if (u->closing) return;
    u->closing = true;
    s->ops.tcp_close(s->ops.ctx, u->conn);
}

// Frames and sends the payload already built at s->tx + MUMBLE_FRAME_HDR.
static void send_built(srv_t *s, user_t *u, uint16_t type, size_t n)
{
    if (u->closing) return;
    uint8_t *h = s->tx;
    h[0] = (uint8_t)(type >> 8); h[1] = (uint8_t)type;
    h[2] = (uint8_t)(n >> 24); h[3] = (uint8_t)(n >> 16); h[4] = (uint8_t)(n >> 8); h[5] = (uint8_t)n;
    if (s->ops.tcp_send(s->ops.ctx, u->conn, s->tx, MUMBLE_FRAME_HDR + n) < 0) {
        LOGW(s, "%s: send failed, dropping", u->name[0] ? u->name : "connection");
        kick(s, u);
    }
}

#define PAYLOAD(s)  ((s)->tx + MUMBLE_FRAME_HDR)
#define ROOM        SRV_MSG_MAX

static void send_raw(srv_t *s, user_t *u, uint16_t type, const uint8_t *p, size_t n)
{
    if (n > ROOM) return;
    memmove(PAYLOAD(s), p, n);
    send_built(s, u, type, n);
}

static bool live(const user_t *u) { return u && u->used && u->authed && !u->closing; }

static void broadcast_built(srv_t *s, uint16_t type, size_t n)
{
    for (int i = 0; i < s->n_slots; i++)
        if (live(s->u[i])) send_built(s, s->u[i], type, n);
}

static void deny(srv_t *s, user_t *u, uint32_t type, uint32_t permission, uint32_t channel, const char *reason)
{
    size_t n = msg_permissiondenied(PAYLOAD(s), ROOM, type, permission, channel, u->session, reason);
    if (n) send_built(s, u, MT_PERMISSIONDENIED, n);
}

static user_t *by_conn(srv_t *s, int conn)
{
    for (int i = 0; i < s->n_slots; i++)
        if (s->u[i] && s->u[i]->used && s->u[i]->conn == conn) return s->u[i];
    return NULL;
}

static int authed_count(const srv_t *s)
{
    int n = 0;
    for (int i = 0; i < s->n_slots; i++) if (live(s->u[i])) n++;
    return n;
}

// ---------------------------------------------------------------- voice

// The talker's packet (no session) re-framed for listeners: header, the
// talker's session, then everything after the talker's header byte.
static size_t reframe(srv_t *s, const user_t *from, const uint8_t *p, size_t n)
{
    s->voice[0] = (uint8_t)((VOICE_OPUS << 5) | VOICE_TARGET_NORMAL);
    size_t k = mvarint_encode(s->voice + 1, sizeof s->voice - 1, from->session);
    if (!k || 1 + k + (n - 1) > sizeof s->voice) return 0;
    memcpy(s->voice + 1 + k, p + 1, n - 1);
    return 1 + k + (n - 1);
}

static void voice_to(srv_t *s, user_t *to, const uint8_t *pkt, size_t n)
{
    if (to->closing) return;
    if (to->udp_ok && to->has_udp) {
        mumble_crypt_encrypt(&to->crypt, pkt, n, s->sealed);
        s->ops.udp_send(s->ops.ctx, &to->udp_addr, s->sealed, n + 4);
    } else {
        send_raw(s, to, MT_UDPTUNNEL, pkt, n);
    }
}

// Who hears a channel: its own users, and Lobby's when the channel is under
// Lobby and lobby_hears_all is set. `in` is the listener's channel.
static bool hears(const srv_t *s, uint32_t in, uint32_t channel)
{
    if (in == channel) return true;
    return s->cfg.lobby_hears_all && in == LOBBY_ID && channel != LOBBY_ID &&
           ch_ok(s, channel) && s->ch[channel].parent == LOBBY_ID;
}

// Whether the user may enter (and, from Lobby, hear) a channel: open, or its
// access token is among the user's tokens.
static bool may_enter(const srv_t *s, const user_t *u, uint32_t id)
{
    if (!ch_ok(s, id) || !s->ch[id].token[0]) return true;
    for (int i = 0; i < u->n_tokens; i++) if (u->token_hash[i] == s->ch[id].token_hash) return true;
    return false;
}

static void evict(srv_t *s, uint32_t id, bool all);

static void take_tokens(user_t *u, const msg_auth_t *a)
{
    u->n_tokens = a->n_tokens;
    memcpy(u->token_hash, a->token_hash, sizeof u->token_hash);
}

static void set_token(chan_t *c, const char *token)
{
    snprintf(c->token, SRV_TOKEN_MAX, "%s", token);
    c->token_hash = msg_token_hash((const uint8_t *)c->token, strlen(c->token));
}

static void handle_voice(srv_t *s, user_t *u, const uint8_t *p, size_t n, bool via_udp)
{
    if (n < 1) return;
    uint8_t type = p[0] >> 5, target = p[0] & 0x1f;
    if (type == VOICE_PING) {                         // a client's UDP liveness ping: echo it
        if (via_udp) {
            mumble_crypt_encrypt(&u->crypt, p, n, s->sealed);
            s->ops.udp_send(s->ops.ctx, &u->udp_addr, s->sealed, n + 4);
        }
        return;
    }
    if (type != VOICE_OPUS) { LOGD(s, "%s: voice type %u dropped (Opus only)", u->name, type); return; }

    // Validate before forwarding: sequence, then the Opus header and its length.
    int64_t seq, hdr;
    size_t pos = 1, k;
    if (!(k = mvarint_decode(p + pos, n - pos, &seq))) return;
    pos += k;
    if (!(k = mvarint_decode(p + pos, n - pos, &hdr))) return;
    pos += k;
    size_t len = (size_t)(hdr & VOICE_LEN_MASK);
    bool last = (hdr & VOICE_LAST_BIT) != 0;
    if (pos + len > n) { LOGD(s, "%s: voice packet truncated", u->name); return; }
    if (u->self_mute) return;

    u->last_voice = now(s);
    if (!u->talking && !last) { u->talking = true; emit(s, SRV_EVT_TALK_START, u, NULL); }
    else if (u->talking && last) { u->talking = false; emit(s, SRV_EVT_TALK_STOP, u, NULL); }

    size_t out = reframe(s, u, p, n);
    if (!out) return;
    if (target == VOICE_TARGET_LOOPBACK) { voice_to(s, u, s->voice, out); return; }
    if (target != VOICE_TARGET_NORMAL) return;        // whispers (voice targets) are not supported
    if (s->monitor && s->ops.monitor)
        for (uint32_t c = 0; c < SRV_CHANNELS_MAX; c++)
            if ((s->monitor >> c & 1) && hears(s, c, u->channel)) {
                s->ops.monitor(s->ops.ctx, u->session, seq, p + pos, len, last);
                break;                                // once, however many monitored channels hear it
            }
    bool to_all = s->broadcast && (s->monitor >> u->channel & 1);   // an announcement: every channel hears it
    for (int i = 0; i < s->n_slots; i++) {
        user_t *l = s->u[i];
        if (!live(l) || l == u || l->self_deaf) continue;
        if (to_all || (hears(s, l->channel, u->channel) && (l->channel == u->channel || may_enter(s, l, u->channel))))
            voice_to(s, l, s->voice, out);
    }
}

// ---------------------------------------------------------------- control messages

static void send_userstate_of(srv_t *s, user_t *to, const user_t *of)
{
    msg_userstate_t m = { .session = of->session, .name = of->name, .has_channel = true, .channel = of->channel };
    if (of->self_mute) { m.has_self_mute = true; m.self_mute = true; }
    if (of->self_deaf) { m.has_self_deaf = true; m.self_deaf = true; }
    size_t n = msg_userstate(PAYLOAD(s), ROOM, &m);
    if (n) send_built(s, to, MT_USERSTATE, n);
}

static void reject(srv_t *s, user_t *u, uint32_t type, const char *reason)
{
    LOGI(s, "rejected '%s': %s", u->name, reason);
    size_t n = msg_reject(PAYLOAD(s), ROOM, type, reason);
    if (n) send_built(s, u, MT_REJECT, n);
    kick(s, u);
}

static bool name_ok(const char *name)
{
    if (!name[0]) return false;
    for (const unsigned char *c = (const unsigned char *)name; *c; c++) if (*c < 0x20 || *c == 0x7f) return false;
    return true;
}

// In time that does not depend on where the two differ.
static bool same_secret(const char *a, const char *b)
{
    size_t na = strlen(a), nb = strlen(b);
    unsigned d = na != nb;
    for (size_t i = 0; i < nb; i++) d |= (unsigned char)a[i < na ? i : na] ^ (unsigned char)b[i];
    return d == 0;
}

static void on_authenticate(srv_t *s, user_t *u, const uint8_t *p, size_t n)
{
    msg_auth_t a;
    if (!msg_decode_authenticate(p, n, &a)) { kick(s, u); return; }
    take_tokens(u, &a);
    if (u->authed) {                                  // a later one only updates them; without the
        LOGD(s, "%s: %d access tokens", u->name, u->n_tokens);   // code it is in, it goes to Lobby
        evict(s, u->channel, false);
        return;
    }
    snprintf(u->name, sizeof u->name, "%s", a.username);
    u->admin = s->cfg.admin_password[0] && !a.password_too_long && same_secret(a.password, s->cfg.admin_password);
    memset(a.password, 0, sizeof a.password);
    if (a.name_too_long || !name_ok(a.username)) { reject(s, u, REJECT_INVALID_USERNAME, "Invalid user name"); return; }

    // The same name again is the same station reconnecting before its old
    // connection timed out (there are no certificates to tell them apart):
    // the new connection replaces the old one.
    for (int i = 0; i < s->n_slots; i++) {
        user_t *o = s->u[i];
        if (live(o) && o != u && !strcmp(o->name, a.username)) {
            LOGI(s, "'%s' connected again; replacing session %u", o->name, (unsigned)o->session);
            size_t m = msg_userremove(PAYLOAD(s), ROOM, o->session, "Connected again");
            o->authed = false;                        // out of broadcasts from here on
            if (m) broadcast_built(s, MT_USERREMOVE, m);
            emit(s, SRV_EVT_LEAVE, o, "connected again");
            kick(s, o);
        }
    }
    if (authed_count(s) >= s->cfg.max_users) { reject(s, u, REJECT_SERVER_FULL, "Server is full"); return; }
    if (!a.opus) LOGW(s, "'%s' does not announce Opus; it will hear nothing it can decode", u->name);

    u->session = s->next_session++;
    u->channel = LOBBY_ID;

    uint8_t key[16], cn[16], sn[16];
    s->ops.random(s->ops.ctx, key, 16);
    s->ops.random(s->ops.ctx, cn, 16);
    s->ops.random(s->ops.ctx, sn, 16);
    mumble_crypt_init(&u->crypt, key, sn, cn);        // the server encrypts with server_nonce
    size_t m = msg_cryptsetup(PAYLOAD(s), ROOM, key, cn, sn);
    send_built(s, u, MT_CRYPTSETUP, m);
    send_built(s, u, MT_CODECVERSION, msg_codecversion(PAYLOAD(s), ROOM));

    for (int i = 0; i < SRV_CHANNELS_MAX; i++) {
        if (!s->ch[i].used) continue;
        m = msg_channelstate(PAYLOAD(s), ROOM, (uint32_t)i, i != 0, s->ch[i].parent, s->ch[i].name, i);
        if (m) send_built(s, u, MT_CHANNELSTATE, m);
    }
    for (int i = 0; i < s->n_slots; i++)
        if (live(s->u[i]) && s->u[i] != u) send_userstate_of(s, u, s->u[i]);

    u->authed = true;
    msg_userstate_t us = { .session = u->session, .name = u->name, .has_channel = true, .channel = u->channel };
    m = msg_userstate(PAYLOAD(s), ROOM, &us);
    if (m) broadcast_built(s, MT_USERSTATE, m);       // everyone, the newcomer included

    m = msg_serversync(PAYLOAD(s), ROOM, u->session, s->cfg.max_bandwidth, s->cfg.welcome, PERM_EVERYONE);
    send_built(s, u, MT_SERVERSYNC, m);
    m = msg_serverconfig(PAYLOAD(s), ROOM, s->cfg.max_bandwidth, SRV_TEXT_MAX, s->cfg.max_users);
    send_built(s, u, MT_SERVERCONFIG, m);

    LOGI(s, "'%s' joined as session %u (%d users)%s", u->name, (unsigned)u->session, authed_count(s), u->admin ? ", admin" : "");
    emit(s, SRV_EVT_JOIN, u, NULL);
}

static void on_userstate(srv_t *s, user_t *u, const uint8_t *p, size_t n)
{
    msg_userstate_in_t m;
    if (!msg_decode_userstate(p, n, &m)) return;
    if (m.has_session && m.session != u->session) {
        uint32_t perm = m.has_channel ? PERM_MOVE : 0x10;            // moving or muting someone else
        deny(s, u, DENY_PERMISSION, perm, u->channel, NULL);
        return;
    }
    msg_userstate_t out = { .session = u->session, .has_actor = true, .actor = u->session };
    bool changed = false;
    if (m.has_channel && m.channel != u->channel) {
        if (!ch_ok(s, m.channel) || !may_enter(s, u, m.channel)) { deny(s, u, DENY_PERMISSION, PERM_ENTER, m.channel, NULL); return; }
        if (u->talking) { u->talking = false; emit(s, SRV_EVT_TALK_STOP, u, NULL); }
        u->channel = m.channel;
        out.has_channel = true; out.channel = m.channel;
        changed = true;
        emit(s, SRV_EVT_MOVE, u, NULL);
    }
    if (m.has_self_deaf) {
        u->self_deaf = m.self_deaf;
        if (m.self_deaf) u->self_mute = true;                     // deafened implies muted
        out.has_self_deaf = true; out.self_deaf = u->self_deaf;
        out.has_self_mute = true; out.self_mute = u->self_mute;
        changed = true;
    }
    if (m.has_self_mute) {
        u->self_mute = m.self_mute;
        if (!m.self_mute) u->self_deaf = false;                   // unmuted implies undeafened
        out.has_self_mute = true; out.self_mute = u->self_mute;
        out.has_self_deaf = true; out.self_deaf = u->self_deaf;
        changed = true;
    }
    if (!changed) return;                             // comments, avatars, plugin data: not kept
    size_t k = msg_userstate(PAYLOAD(s), ROOM, &out);
    if (k) broadcast_built(s, MT_USERSTATE, k);
}

// Delivered to the channels and users it names (trees are treated as their
// channel alone), stamped with the sender as actor.
static void on_textmessage(srv_t *s, user_t *u, const uint8_t *p, size_t n)
{
    pb_reader_t r; pb_field_t f;
    uint32_t chans[SRV_CHANNELS_MAX], sessions[16];
    int nc = 0, ns = 0;
    const uint8_t *text = NULL; size_t text_len = 0;
    pb_r_init(&r, p, n);
    while (pb_r_next(&r, &f)) {
        if (f.wire == 0 && f.field == 2 && ns < 16) sessions[ns++] = (uint32_t)f.varint;
        else if (f.wire == 0 && (f.field == 3 || f.field == 4) && nc < SRV_CHANNELS_MAX) chans[nc++] = (uint32_t)f.varint;
        else if (f.wire == 2 && f.field == 5) { text = f.data; text_len = f.len; }
    }
    if (r.error || !text) return;
    if (text_len > SRV_TEXT_MAX) { deny(s, u, DENY_TEXT_TOO_LONG, 0, u->channel, NULL); return; }

    pb_writer_t w; pb_w_init(&w, PAYLOAD(s), ROOM);
    pb_w_varint(&w, 1, u->session);
    for (int i = 0; i < ns; i++) pb_w_varint(&w, 2, sessions[i]);
    for (int i = 0; i < nc; i++) pb_w_varint(&w, 3, chans[i]);
    pb_w_bytes(&w, 5, text, text_len);
    if (w.overflow) return;
    for (int i = 0; i < s->n_slots; i++) {
        user_t *l = s->u[i];
        if (!live(l) || l == u) continue;
        bool to = false;
        for (int k = 0; k < ns && !to; k++) to = l->session == sessions[k];
        for (int k = 0; k < nc && !to; k++) to = l->channel == chans[k];
        if (to) send_built(s, l, MT_TEXTMESSAGE, w.len);
    }
}

static void dispatch(srv_t *s, user_t *u, uint16_t type, const uint8_t *p, size_t n)
{
    if (!u->authed && type != MT_VERSION && type != MT_AUTHENTICATE && type != MT_PING) return;
    switch (type) {
    case MT_VERSION:
        msg_decode_version(p, n, &u->version);
        break;
    case MT_AUTHENTICATE:
        on_authenticate(s, u, p, n);
        break;
    case MT_PING: {
        uint64_t ts;
        if (!msg_decode_ping(p, n, &ts)) break;
        size_t m = msg_ping(PAYLOAD(s), ROOM, ts, u->crypt.good, u->crypt.late, u->crypt.lost, u->crypt.resync);
        if (m) send_built(s, u, MT_PING, m);
        break;
    }
    case MT_UDPTUNNEL:
        if (u->udp_ok) LOGD(s, "%s: voice over the tunnel; UDP to it stops", u->name);
        u->udp_ok = false;                            // the client gave up on UDP: answer in kind
        handle_voice(s, u, p, n, false);
        break;
    case MT_USERSTATE:
        on_userstate(s, u, p, n);
        break;
    case MT_TEXTMESSAGE:
        on_textmessage(s, u, p, n);
        break;
    case MT_CRYPTSETUP: {
        msg_cryptsetup_in_t c;
        if (!msg_decode_cryptsetup(p, n, &c)) break;
        if (c.has_client_nonce) {                     // the client's nonce, after it lost sync
            mumble_crypt_set_decrypt_iv(&u->crypt, c.client_nonce);
            u->crypt.resync++;
        } else {                                      // it asks for ours
            size_t m = msg_cryptsetup(PAYLOAD(s), ROOM, NULL, NULL, u->crypt.encrypt_iv);
            if (m) send_built(s, u, MT_CRYPTSETUP, m);
        }
        break;
    }
    case MT_PERMISSIONQUERY: {
        uint32_t ch;
        if (!msg_decode_permissionquery(p, n, &ch)) break;
        size_t m = msg_permissionquery(PAYLOAD(s), ROOM, ch, may_enter(s, u, ch) ? PERM_EVERYONE : PERM_EVERYONE & ~PERM_ENTER);
        if (m) send_built(s, u, MT_PERMISSIONQUERY, m);
        break;
    }
    case MT_CHANNELSTATE:
    case MT_CHANNELREMOVE:
        deny(s, u, DENY_PERMISSION, PERM_MAKECHANNEL, u->channel, NULL);
        break;
    case MT_USERREMOVE:
        deny(s, u, DENY_PERMISSION, PERM_KICK, u->channel, NULL);
        break;
    default:                                          // VoiceTarget, UserStats, ACL, RequestBlob...: unsupported
        LOGD(s, "%s: message type %u ignored", u->name, type);
        break;
    }
}

// ---------------------------------------------------------------- connections

static void user_free(srv_t *s, int slot)
{
    user_t *u = s->u[slot];
    if (!u) return;
    free(u->body);
    free(u);
    s->u[slot] = NULL;
}

bool srv_conn_open(srv_t *s, int conn, const srv_addr_t *peer)
{
    int slot = -1;
    for (int i = 0; i < s->n_slots && slot < 0; i++) if (!s->u[i]) slot = i;
    if (slot < 0) { LOGW(s, "no free slot for a connection"); return false; }
    user_t *u = calloc(1, sizeof *u);
    if (!u) return false;
    u->used = true;
    u->conn = conn;
    u->tcp_addr = *peer;
    u->last_rx = now(s);
    s->u[slot] = u;
    size_t n = msg_version(PAYLOAD(s), ROOM, SRV_VERSION, RELEASE, s->cfg.os, s->cfg.os_version);
    send_built(s, u, MT_VERSION, n);
    return true;
}

void srv_conn_data(srv_t *s, int conn, const uint8_t *p, size_t n)
{
    user_t *u = by_conn(s, conn);
    if (!u) return;
    u->last_rx = now(s);
    while (n > 0 && !u->closing) {
        if (u->hdr_n < MUMBLE_FRAME_HDR) {
            size_t k = MUMBLE_FRAME_HDR - u->hdr_n;
            if (k > n) k = n;
            memcpy(u->hdr + u->hdr_n, p, k);
            u->hdr_n = (uint8_t)(u->hdr_n + k); p += k; n -= k;
            if (u->hdr_n < MUMBLE_FRAME_HDR) return;
            u->type = (uint16_t)((u->hdr[0] << 8) | u->hdr[1]);
            u->body_len = ((uint32_t)u->hdr[2] << 24) | ((uint32_t)u->hdr[3] << 16) | ((uint32_t)u->hdr[4] << 8) | u->hdr[5];
            u->body_n = 0;
            u->skip = u->body_len > SRV_MSG_MAX;
            if (u->skip) LOGD(s, "%s: skipping a %u-byte message of type %u", u->name, (unsigned)u->body_len, u->type);
            if (u->body_len == 0) { u->hdr_n = 0; dispatch(s, u, u->type, NULL, 0); continue; }
        }
        size_t want = u->body_len - u->body_n;
        if (u->skip) {
            size_t k = want < n ? want : n;
            u->body_n += (uint32_t)k; p += k; n -= k;
            if (u->body_n == u->body_len) { u->skip = false; u->hdr_n = 0; }
            continue;
        }
        if (u->body_n == 0 && n >= want) {            // whole message in this chunk
            u->hdr_n = 0;
            dispatch(s, u, u->type, p, want);
            p += want; n -= want;
            continue;
        }
        if (!u->body && !(u->body = malloc(u->body_len))) { LOGE(s, "no memory for a message"); kick(s, u); return; }
        size_t k = want < n ? want : n;
        memcpy(u->body + u->body_n, p, k);
        u->body_n += (uint32_t)k; p += k; n -= k;
        if (u->body_n == u->body_len) {
            uint8_t *b = u->body;
            u->body = NULL;
            u->hdr_n = 0;
            dispatch(s, u, u->type, b, u->body_len);
            free(b);
        }
    }
}

void srv_conn_closed(srv_t *s, int conn)
{
    for (int i = 0; i < s->n_slots; i++) {
        user_t *u = s->u[i];
        if (!u || !u->used || u->conn != conn) continue;
        if (u->authed) {
            u->authed = false;
            if (u->talking) emit(s, SRV_EVT_TALK_STOP, u, NULL);
            size_t m = msg_userremove(PAYLOAD(s), ROOM, u->session, NULL);
            if (m) broadcast_built(s, MT_USERREMOVE, m);
            LOGI(s, "'%s' left (%d users)", u->name, authed_count(s));
            emit(s, SRV_EVT_LEAVE, u, u->closing ? "dropped" : "disconnected");
        }
        user_free(s, i);
        return;
    }
}

// ---------------------------------------------------------------- UDP

static bool same(const srv_addr_t *a, const srv_addr_t *b) { return a->ip == b->ip && a->port == b->port; }

// Mumble's server-list ping: 12 bytes, a zero word and an 8-byte ident. The
// answer is the version, the ident, users, maximum users and bandwidth.
static void list_ping(srv_t *s, const srv_addr_t *from, const uint8_t *p)
{
    uint8_t r[24];
    uint32_t v[5] = { SRV_VERSION, 0, (uint32_t)authed_count(s), s->cfg.max_users, s->cfg.max_bandwidth };
    for (int i = 0; i < 4; i++) r[i] = (uint8_t)(v[0] >> (24 - 8 * i));
    memcpy(r + 4, p + 4, 8);
    for (int k = 2; k < 5; k++) for (int i = 0; i < 4; i++) r[12 + 4 * (k - 2) + i] = (uint8_t)(v[k] >> (24 - 8 * i));
    s->ops.udp_send(s->ops.ctx, from, r, sizeof r);
}

// A station looking for a server: name, port, certificate and room, to the sender.
static void discovery_reply(srv_t *s, const srv_addr_t *from, uint32_t nonce)
{
    ntrk_reply_t r = { .nonce = nonce, .port = s->cfg.port, .users = (uint16_t)authed_count(s), .max_users = s->cfg.max_users };
    memcpy(r.sha256, s->cfg.cert_sha256, 32);
    snprintf(r.name, sizeof r.name, "%s", s->ch[0].name);
    uint8_t b[NTRK_REPLY_MAX];
    size_t n = ntrk_reply_encode(b, sizeof b, &r);
    if (n) s->ops.udp_send(s->ops.ctx, from, b, n);
    LOGD(s, "discovery probe from %u.%u.%u.%u answered", (unsigned)(from->ip >> 24), (unsigned)(from->ip >> 16 & 255),
         (unsigned)(from->ip >> 8 & 255), (unsigned)(from->ip & 255));
}

void srv_udp(srv_t *s, const srv_addr_t *from, const uint8_t *p, size_t n)
{
    if (n == 12 && !p[0] && !p[1] && !p[2] && !p[3]) { list_ping(s, from, p); return; }
    uint32_t nonce;
    if (ntrk_probe_decode(p, n, &nonce)) { discovery_reply(s, from, nonce); return; }
    if (n < 5 || n - 4 > sizeof s->plain) return;
    user_t *u = NULL;
    for (int i = 0; i < s->n_slots && !u; i++) {      // a known address
        user_t *c = s->u[i];
        if (live(c) && c->has_udp && same(&c->udp_addr, from) && mumble_crypt_decrypt(&c->crypt, p, n, s->plain)) u = c;
    }
    for (int i = 0; i < s->n_slots && !u; i++) {      // else whoever, from that IP, can decrypt it
        user_t *c = s->u[i];
        if (!live(c) || c->tcp_addr.ip != from->ip || (c->has_udp && same(&c->udp_addr, from))) continue;
        if (mumble_crypt_decrypt(&c->crypt, p, n, s->plain)) {
            u = c;
            if (!c->has_udp || !same(&c->udp_addr, from)) LOGI(s, "%s: voice over UDP", c->name);
            c->udp_addr = *from;
            c->has_udp = true;
        }
    }
    if (!u) return;
    u->udp_ok = true;
    u->last_rx = now(s);
    handle_voice(s, u, s->plain, n - 4, true);
}

// ---------------------------------------------------------------- lifecycle

void srv_tick(srv_t *s)
{
    uint32_t t = now(s);
    for (int i = 0; i < s->n_slots; i++) {
        user_t *u = s->u[i];
        if (!u || !u->used || u->closing) continue;
        if ((uint32_t)(t - u->last_rx) > SRV_TIMEOUT_MS) {
            LOGI(s, "%s: nothing for %u s, dropping", u->name[0] ? u->name : "connection", SRV_TIMEOUT_MS / 1000);
            kick(s, u);
            continue;
        }
        if (u->talking && (uint32_t)(t - u->last_voice) > TALK_IDLE_MS) {
            u->talking = false;
            emit(s, SRV_EVT_TALK_STOP, u, NULL);
        }
    }
}

void srv_cfg_defaults(srv_cfg_t *cfg)
{
    memset(cfg, 0, sizeof *cfg);
    snprintf(cfg->root, sizeof cfg->root, "ntrak");
    snprintf(cfg->lobby, sizeof cfg->lobby, "Lobby");
    static const char *subs[] = { "Red", "Blue", "Green", "Purple" };
    for (int i = 0; i < 4; i++) snprintf(cfg->sub[i], sizeof cfg->sub[i], "%s", subs[i]);
    cfg->lobby_hears_all = true;
    cfg->max_users = 50;
    cfg->max_bandwidth = 72000;
    cfg->log_level = 2;
    cfg->port = 64738;
}

srv_t *srv_create(const srv_cfg_t *cfg, const srv_ops_t *ops)
{
    srv_t *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->cfg = *cfg;
    s->ops = *ops;
    if (s->cfg.max_users < 1) s->cfg.max_users = 1;
    s->n_slots = s->cfg.max_users + SLOTS_EXTRA;
    s->u = calloc((size_t)s->n_slots, sizeof *s->u);
    if (!s->u) { free(s); return NULL; }
    s->next_session = 1;
    snprintf(s->ch[0].name, SRV_NAME_MAX, "%s", cfg->root[0] ? cfg->root : "Root");
    snprintf(s->ch[1].name, SRV_NAME_MAX, "%s", cfg->lobby[0] ? cfg->lobby : "Lobby");
    s->ch[0].used = s->ch[1].used = true;
    s->ch[1].parent = 0;
    for (int i = 0; i < SRV_SUBCHANNELS_MAX; i++) {
        if (!cfg->sub[i][0]) continue;
        chan_t *c = &s->ch[2 + i];                    // its slot's id, empty slots before it or not
        snprintf(c->name, SRV_NAME_MAX, "%s", cfg->sub[i]);
        set_token(c, cfg->sub_token[i]);
        c->parent = LOBBY_ID;
        c->used = true;
    }
    return s;
}

void srv_destroy(srv_t *s)
{
    if (!s) return;
    for (int i = 0; i < s->n_slots; i++) user_free(s, i);
    free(s->u);
    free(s);
}

// ---------------------------------------------------------------- status

int srv_user_count(const srv_t *s) { return authed_count(s); }

int srv_talking(const srv_t *s)
{
    int n = 0;
    for (int i = 0; i < s->n_slots; i++) if (live(s->u[i]) && s->u[i]->talking) n++;
    return n;
}
int srv_channel_count(const srv_t *s)
{
    int n = 0;
    for (int i = 0; i < SRV_CHANNELS_MAX; i++) n += s->ch[i].used;
    return n;
}

void srv_set_monitor(srv_t *s, uint32_t channels)
{
    uint32_t in_use = 0;
    for (int i = 0; i < SRV_CHANNELS_MAX; i++) if (s->ch[i].used) in_use |= 1u << i;
    s->monitor = channels & in_use;
}
uint32_t srv_monitor(const srv_t *s) { return s->monitor; }
void srv_set_broadcast(srv_t *s, bool on) { s->broadcast = on; }

void srv_set_admin_password(srv_t *s, const char *password)
{
    if (!strcmp(s->cfg.admin_password, password)) return;
    snprintf(s->cfg.admin_password, sizeof s->cfg.admin_password, "%s", password);
    int n = 0;
    for (int i = 0; i < s->n_slots; i++) if (live(s->u[i]) && s->u[i]->admin) { s->u[i]->admin = false; n++; }
    LOGI(s, "admin password %s; %d users no longer admin", password[0] ? "changed" : "removed", n);
}
bool srv_broadcast(const srv_t *s) { return s->broadcast; }

bool srv_channel_path(const srv_t *s, uint32_t id, char *buf, size_t cap)
{
    if (!ch_ok(s, id) || cap == 0) return false;
    int w;
    if (id == 0) w = snprintf(buf, cap, "/");
    else if (s->ch[id].parent == 0) w = snprintf(buf, cap, "%s", s->ch[id].name);
    else w = snprintf(buf, cap, "%s/%s", s->ch[s->ch[id].parent].name, s->ch[id].name);
    return w >= 0 && (size_t)w < cap;
}

int srv_users(const srv_t *s, srv_user_info_t *out, int cap)
{
    int n = 0;
    uint32_t t = s->ops.now_ms(s->ops.ctx);
    for (int i = 0; i < s->n_slots && n < cap; i++) {
        const user_t *u = s->u[i];
        if (!live(u)) continue;
        srv_user_info_t *o = &out[n++];
        memset(o, 0, sizeof *o);
        o->session = u->session;
        o->addr = u->tcp_addr;
        snprintf(o->name, sizeof o->name, "%s", u->name);
        if (!srv_channel_path(s, u->channel, o->channel, sizeof o->channel)) o->channel[0] = 0;
        o->udp = u->udp_ok && u->has_udp;
        o->talking = u->talking;
        o->self_mute = u->self_mute;
        o->self_deaf = u->self_deaf;
        o->admin = u->admin;
        o->idle_ms = t - u->last_rx;
        o->udp_good = u->crypt.good; o->udp_late = u->crypt.late; o->udp_lost = u->crypt.lost;
    }
    return n;
}

// ---------------------------------------------------------------- editing the tree

// Whether `name` may be channel `id`'s (the configuration's rules: server_config_check).
static const char *name_problem(const srv_t *s, uint32_t id, const char *name)
{
    size_t n = name ? strlen(name) : 0;
    if (n == 0) return "A channel needs a name";
    if (n >= SRV_NAME_MAX) return "That name is too long";
    if (strchr(name, '/')) return "Channel names cannot contain '/': stations use it in paths";
    if (id == 0) return NULL;                         // the root's name is in no path, so it may repeat
    for (uint32_t i = 1; i < SRV_CHANNELS_MAX; i++)
        if (i != id && s->ch[i].used && !strcmp(s->ch[i].name, name))
            return i == LOBBY_ID || id == LOBBY_ID ? "Lobby and a channel under it cannot share a name"
                                                   : "Another channel already has that name";
    return NULL;
}

static void announce_channel(srv_t *s, uint32_t id)
{
    chan_t *c = &s->ch[id];
    size_t m = msg_channelstate(PAYLOAD(s), ROOM, id, id != 0, c->parent, c->name, (int32_t)id);
    if (m) broadcast_built(s, MT_CHANNELSTATE, m);
}

const char *srv_channel_add(srv_t *s, const char *name, uint32_t *id)
{
    uint32_t free_id = 0;
    for (uint32_t i = 2; i < SRV_CHANNELS_MAX && !free_id; i++) if (!s->ch[i].used) free_id = i;
    if (!free_id) return "There is room for no more channels";
    const char *why = name_problem(s, free_id, name);
    if (why) return why;
    chan_t *c = &s->ch[free_id];
    snprintf(c->name, SRV_NAME_MAX, "%s", name);
    c->parent = LOBBY_ID;
    set_token(c, "");
    c->used = true;
    announce_channel(s, free_id);
    LOGI(s, "channel %u '%s' added", (unsigned)free_id, c->name);
    if (id) *id = free_id;
    return NULL;
}

const char *srv_channel_rename(srv_t *s, uint32_t id, const char *name)
{
    if (!ch_ok(s, id)) return "No such channel";
    const char *why = name_problem(s, id, name);
    if (why) return why;
    LOGI(s, "channel %u '%s' renamed '%s'", (unsigned)id, s->ch[id].name, name);
    snprintf(s->ch[id].name, SRV_NAME_MAX, "%s", name);
    announce_channel(s, id);
    return NULL;
}

// Users of a channel to Lobby, each as a move everyone hears: all of them, or
// only those the channel's access token now keeps out.
static void evict(srv_t *s, uint32_t id, bool all)
{
    for (int i = 0; i < s->n_slots; i++) {
        user_t *u = s->u[i];
        if (!live(u) || u->channel != id || (!all && may_enter(s, u, id))) continue;
        if (u->talking) { u->talking = false; emit(s, SRV_EVT_TALK_STOP, u, NULL); }
        u->channel = LOBBY_ID;
        msg_userstate_t out = { .session = u->session, .has_channel = true, .channel = LOBBY_ID };
        size_t m = msg_userstate(PAYLOAD(s), ROOM, &out);
        if (m) broadcast_built(s, MT_USERSTATE, m);
        emit(s, SRV_EVT_MOVE, u, NULL);
    }
}

const char *srv_channel_remove(srv_t *s, uint32_t id)
{
    if (!ch_ok(s, id)) return "No such channel";
    if (id < 2) return "The server's own channel and Lobby cannot be removed";
    evict(s, id, true);
    LOGI(s, "channel %u '%s' removed", (unsigned)id, s->ch[id].name);
    s->ch[id].used = false;
    set_token(&s->ch[id], "");
    s->monitor &= ~(1u << id);
    size_t m = msg_channelremove(PAYLOAD(s), ROOM, id);
    if (m) broadcast_built(s, MT_CHANNELREMOVE, m);
    return NULL;
}

const char *srv_channel_set_token(srv_t *s, uint32_t id, const char *token)
{
    if (!ch_ok(s, id)) return "No such channel";
    if (id < 2) return "Only a channel under Lobby can have an access token";
    if (strlen(token) >= SRV_TOKEN_MAX) return "That access token is too long";
    if (strchr(token, ',')) return "An access token cannot contain ',': lists of them are written with commas";
    set_token(&s->ch[id], token);
    LOGI(s, "channel %u '%s' %s", (unsigned)id, s->ch[id].name, token[0] ? "has an access token" : "is open to all");
    evict(s, id, false);
    return NULL;
}

const char *srv_channel_token(const srv_t *s, uint32_t id) { return ch_ok(s, id) ? s->ch[id].token : ""; }
