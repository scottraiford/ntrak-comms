// The server core against the stations' own Mumble client, in one process:
// memory pipes stand in for TLS and UDP, one clock drives both ends. A raw
// connection covers what the client never sends (split frames, oversized
// messages, text, loopback, channel edits).

#include "check.h"
#include "mumble/mumble.h"
#include "mumble_wire/crypt.h"
#include "mumble_wire/discovery.h"
#include "mumble_wire/mvarint.h"
#include "mumble_wire/pb.h"
#include "mumble_wire/wire.h"
#include "server_core/server.h"

#include <string.h>

static uint32_t clock_ms = 1000;
static uint32_t now_c(void) { return clock_ms; }

// ---------------------------------------------------------------- pipes

#define INBOX 65536
typedef struct { uint8_t buf[INBOX]; size_t head, len; } fifo_t;
static void fifo_put(fifo_t *f, const void *p, size_t n) { CHECK(f->len + n <= INBOX); memcpy(f->buf + f->len, p, n); f->len += n; }
static size_t fifo_get(fifo_t *f, void *p, size_t cap)
{
    size_t n = f->len - f->head < cap ? f->len - f->head : cap;
    memcpy(p, f->buf + f->head, n);
    f->head += n;
    if (f->head == f->len) f->head = f->len = 0;
    return n;
}

// Datagrams keep their boundaries.
#define DGRAMS 256
typedef struct { uint8_t d[DGRAMS][1200]; size_t len[DGRAMS]; int head, count; } dq_t;
static void dq_put(dq_t *q, const void *p, size_t n) { CHECK(q->count < DGRAMS && n <= 1200); int i = (q->head + q->count++) % DGRAMS; memcpy(q->d[i], p, n); q->len[i] = n; }
static int dq_get(dq_t *q, void *p, size_t cap)
{
    if (!q->count) return 0;
    size_t n = q->len[q->head] < cap ? q->len[q->head] : cap;
    memcpy(p, q->d[q->head], n);
    q->head = (q->head + 1) % DGRAMS; q->count--;
    return (int)n;
}

typedef struct peer {
    int        conn;
    srv_addr_t tcp, udp;
    fifo_t     in;              // server -> this end, control stream
    dq_t       uin;             // server -> this end, datagrams
    bool       open, close_asked, udp_on;
    // events seen by a client
    mumble_client_t *c;
    int  voice_n, voice_udp_n, rejects, texts;
    uint32_t last_voice_session;
    uint8_t  last_voice[64]; size_t last_voice_len;
} peer_t;

#define PEERS 8
static peer_t peers[PEERS];
static srv_t *srv;

static peer_t *by_conn(int conn) { for (int i = 0; i < PEERS; i++) if (peers[i].conn == conn) return &peers[i]; return NULL; }

// ---- the server's ops ----
static int  o_tcp_send(void *ctx, int conn, const void *b, size_t n) { peer_t *p = by_conn(conn); CHECK(p); if (p->open) fifo_put(&p->in, b, n); return 0; }
static void o_tcp_close(void *ctx, int conn) { peer_t *p = by_conn(conn); CHECK(p); p->close_asked = true; }
static int  o_udp_send(void *ctx, const srv_addr_t *to, const void *b, size_t n)
{
    for (int i = 0; i < PEERS; i++)
        if (peers[i].udp_on && peers[i].udp.ip == to->ip && peers[i].udp.port == to->port) { dq_put(&peers[i].uin, b, n); return 0; }
    return 0;
}
static uint32_t o_now(void *ctx) { return clock_ms; }
static uint32_t rng_state = 12345;
static void o_random(void *ctx, void *b, size_t n) { uint8_t *p = b; while (n--) { rng_state = rng_state * 1103515245u + 12345u; *p++ = (uint8_t)(rng_state >> 16); } }
static int srv_events[5];
static void o_event(void *ctx, const srv_event_t *ev) { srv_events[ev->kind]++; }
static struct { int n, lasts; uint32_t session; int64_t seq; size_t len; uint8_t first; } mon;
static void o_monitor(void *ctx, uint32_t session, int64_t seq, const uint8_t *opus, size_t len, bool last)
{
    mon.n++; mon.lasts += last; mon.session = session; mon.seq = seq; mon.len = len; mon.first = len ? opus[0] : 0;
}
static const srv_ops_t ops = { .tcp_send = o_tcp_send, .tcp_close = o_tcp_close, .udp_send = o_udp_send,
                               .now_ms = o_now, .random = o_random, .event = o_event, .monitor = o_monitor };

// ---- the client's transport ----
static int t_connect(void *ctx, const char *host, uint16_t port)
{
    peer_t *p = ctx;
    p->open = true;
    return srv_conn_open(srv, p->conn, &p->tcp) ? 0 : -1;
}
static int t_read(void *ctx, void *buf, size_t len, uint32_t timeout_ms)
{
    peer_t *p = ctx;
    if (!p->open) return -1;
    size_t n = fifo_get(&p->in, buf, len);
    if (!n && p->close_asked) return -1;
    return (int)n;
}
static int t_write(void *ctx, const void *buf, size_t len) { peer_t *p = ctx; if (!p->open) return -1; srv_conn_data(srv, p->conn, buf, len); return 0; }
static void t_close(void *ctx)
{
    peer_t *p = ctx;
    if (p->open) { p->open = false; srv_conn_closed(srv, p->conn); }
}
static int  u_open(void *ctx, const char *host, uint16_t port) { ((peer_t *)ctx)->udp_on = true; return 0; }
static int  u_send(void *ctx, const void *b, size_t n) { peer_t *p = ctx; srv_udp(srv, &p->udp, b, n); return 0; }
static int  u_recv(void *ctx, void *b, size_t cap) { return dq_get(&((peer_t *)ctx)->uin, b, cap); }
static void u_close(void *ctx) { ((peer_t *)ctx)->udp_on = false; }

static void on_event(void *user, const mumble_event_t *ev)
{
    peer_t *p = user;
    if (ev->kind == MUMBLE_EVT_VOICE) {
        p->voice_n++;
        if (ev->voice.udp) p->voice_udp_n++;
        p->last_voice_session = ev->voice.session;
        p->last_voice_len = ev->voice.len < sizeof p->last_voice ? ev->voice.len : sizeof p->last_voice;
        memcpy(p->last_voice, ev->voice.data, p->last_voice_len);
    } else if (ev->kind == MUMBLE_EVT_REJECT) {
        p->rejects++;
    } else if (ev->kind == MUMBLE_EVT_TEXT) {
        p->texts++;
    }
}

static mumble_transport_t trs[PEERS];
static mumble_udp_t udps[PEERS];

static const char *next_password;          // the next client() presents it as the server password

static peer_t *client(int i, const char *name, bool with_udp)
{
    peer_t *p = &peers[i];
    if (p->c) mumble_client_destroy(p->c);
    memset(p, 0, sizeof *p);
    p->conn = 100 + i;
    p->tcp = (srv_addr_t){ .ip = 0x0a000001u + (uint32_t)i, .port = 40000 };
    p->udp = (srv_addr_t){ .ip = p->tcp.ip, .port = 50000 };
    trs[i] = (mumble_transport_t){ .ctx = p, .connect = t_connect, .read = t_read, .write = t_write, .close = t_close };
    udps[i] = (mumble_udp_t){ .ctx = p, .open = u_open, .send = u_send, .recv = u_recv, .close = u_close };
    mumble_config_t cfg = { .host = "server", .username = name, .password = next_password, .now_ms = now_c, .on_event = on_event, .user = p };
    CHECK(mumble_client_create(&p->c, &cfg, &trs[i], with_udp ? &udps[i] : NULL) == MUMBLE_OK);
    CHECK(mumble_client_connect(p->c) == MUMBLE_OK);
    return p;
}

// Lets everything settle: the server's asked-for closes are carried out, every
// client reads what is waiting, the clock moves.
static void pump(int rounds, uint32_t step_ms)
{
    for (int r = 0; r < rounds; r++) {
        for (int i = 0; i < PEERS; i++) {
            peer_t *p = &peers[i];
            if (p->c) mumble_client_poll(p->c, 0);
        }
        for (int i = 0; i < PEERS; i++) {
            peer_t *p = &peers[i];
            if (p->close_asked && p->open && !p->c) { p->open = false; srv_conn_closed(srv, p->conn); }
        }
        clock_ms += step_ms;
        srv_tick(srv);
    }
}

static void talk(peer_t *p, uint8_t tag, int frames)
{
    uint8_t opus[40];
    memset(opus, tag, sizeof opus);
    static int64_t seq = 0;
    for (int i = 0; i < frames; i++) { CHECK(mumble_send_voice(p->c, opus, sizeof opus, seq, i == frames - 1) == MUMBLE_OK); seq += 2; }
    pump(2, 1);
}

static void join(peer_t *p, const char *path)
{
    int id = mumble_find_channel_path(p->c, path);
    CHECK(id >= 0);
    CHECK(mumble_join_channel(p->c, (uint32_t)id) == MUMBLE_OK);
    pump(3, 1);
    CHECK(mumble_client_channel(p->c) == id);
}

// ---------------------------------------------------------------- raw connection

static peer_t *raw(int i)
{
    peer_t *p = &peers[i];
    if (p->c) { mumble_client_destroy(p->c); }
    memset(p, 0, sizeof *p);
    p->conn = 100 + i;
    p->tcp = (srv_addr_t){ .ip = 0x0a000001u + (uint32_t)i, .port = 40000 };
    p->open = true;
    CHECK(srv_conn_open(srv, p->conn, &p->tcp));
    return p;
}

static void raw_send(peer_t *p, uint16_t type, const uint8_t *payload, size_t n, size_t chunk)
{
    uint8_t f[4096];
    CHECK(n + 6 <= sizeof f);
    f[0] = (uint8_t)(type >> 8); f[1] = (uint8_t)type;
    f[2] = (uint8_t)(n >> 24); f[3] = (uint8_t)(n >> 16); f[4] = (uint8_t)(n >> 8); f[5] = (uint8_t)n;
    memcpy(f + 6, payload, n);
    for (size_t o = 0; o < n + 6; o += chunk) srv_conn_data(srv, p->conn, f + o, (n + 6 - o) < chunk ? (n + 6 - o) : chunk);
}

// Next frame of `type` waiting for this end, skipping others; its payload length or -1.
static int raw_expect(peer_t *p, uint16_t type, uint8_t *out, size_t cap)
{
    for (;;) {
        uint8_t h[6];
        if (fifo_get(&p->in, h, 6) < 6) return -1;
        uint16_t t = (uint16_t)((h[0] << 8) | h[1]);
        uint32_t n = ((uint32_t)h[2] << 24) | ((uint32_t)h[3] << 16) | ((uint32_t)h[4] << 8) | h[5];
        uint8_t tmp[4096];
        CHECK(n <= sizeof tmp);
        CHECK(fifo_get(&p->in, tmp, n) == n);
        if (t != type) continue;
        if (out) memcpy(out, tmp, n < cap ? n : cap);
        return (int)n;
    }
}

static size_t enc_auth(uint8_t *b, const char *name)
{
    pb_writer_t w; pb_w_init(&w, b, 256);
    pb_w_string(&w, 1, name);
    pb_w_bool(&w, 5, true);
    return w.len;
}

static int admin_of(const char *name)       // 1 admin, 0 not, -1 not connected
{
    srv_user_info_t ui[8];
    int n = srv_users(srv, ui, 8);
    for (int i = 0; i < n; i++) if (!strcmp(ui[i].name, name)) return ui[i].admin;
    return -1;
}

static void drop(peer_t *p)                 // the client goes away
{
    if (p->c) mumble_client_destroy(p->c);
    p->c = NULL;
    if (p->open) { p->open = false; srv_conn_closed(srv, p->conn); }
    pump(2, 1);
}

static uint32_t serversync_session(const uint8_t *p, int n)
{
    pb_reader_t r; pb_field_t f; pb_r_init(&r, p, (size_t)n);
    while (pb_r_next(&r, &f)) if (f.field == 1) return (uint32_t)f.varint;
    return 0;
}

// ---------------------------------------------------------------- tests

int main(void)
{
    srv_cfg_t cfg;
    srv_cfg_defaults(&cfg);
    cfg.max_users = 5;
    cfg.log_level = -1;
    memset(cfg.cert_sha256, 0x5A, sizeof cfg.cert_sha256);
    srv = srv_create(&cfg, &ops);
    CHECK(srv);
    CHECK(srv_channel_count(srv) == 6);
    char path[64];
    CHECK(srv_channel_path(srv, 0, path, sizeof path) && !strcmp(path, "/"));
    CHECK(srv_channel_path(srv, 1, path, sizeof path) && !strcmp(path, "Lobby"));
    CHECK(srv_channel_path(srv, 2, path, sizeof path) && !strcmp(path, "Lobby/Red"));

    // ---- two stations connect, over the tunnel only ----
    peer_t *a = client(0, "Demo 1", false);
    peer_t *b = client(1, "Demo 2", false);
    pump(4, 1);
    CHECK(mumble_client_state(a->c) == MUMBLE_READY);
    CHECK(mumble_client_state(b->c) == MUMBLE_READY);
    CHECK(mumble_client_opus(a->c));
    CHECK(mumble_client_session(a->c) != mumble_client_session(b->c));
    CHECK(mumble_client_channel(a->c) == 1);                       // arrive in Lobby
    CHECK(mumble_channel_count(a->c) == 6);
    CHECK(mumble_find_channel_path(a->c, "Lobby/Red") == 2);
    CHECK(mumble_find_channel_path(a->c, "Lobby/Purple") == 5);
    CHECK(mumble_user_name(a->c, mumble_client_session(b->c)) && !strcmp(mumble_user_name(a->c, mumble_client_session(b->c)), "Demo 2"));
    CHECK(srv_user_count(srv) == 2);
    CHECK(srv_events[SRV_EVT_JOIN] == 2);

    // ---- both in Red: a talks, b hears it, tunnelled ----
    join(a, "Lobby/Red");
    join(b, "Lobby/Red");
    CHECK(mumble_user_name(b->c, mumble_client_session(a->c)));
    CHECK(srv_talking(srv) == 0);
    { uint8_t op[40] = { 0xA0 }; CHECK(mumble_send_voice(a->c, op, sizeof op, 0, false) == MUMBLE_OK); }
    CHECK(srv_talking(srv) == 1);
    clock_ms += 600; srv_tick(srv);                                 // silence ends it without a last bit
    CHECK(srv_talking(srv) == 0);
    pump(2, 1);
    b->voice_n = 0;
    srv_events[SRV_EVT_TALK_START] = srv_events[SRV_EVT_TALK_STOP] = 0;
    talk(a, 0xA1, 5);
    CHECK(b->voice_n == 5);
    CHECK(b->voice_udp_n == 0);
    CHECK(b->last_voice_session == mumble_client_session(a->c));
    CHECK(b->last_voice_len == 40 && b->last_voice[0] == 0xA1);
    CHECK(a->voice_n == 0);                                         // nobody hears themselves
    CHECK(srv_events[SRV_EVT_TALK_START] == 1 && srv_events[SRV_EVT_TALK_STOP] == 1);

    // ---- isolation: b in Blue hears nothing from Red ----
    join(b, "Lobby/Blue");
    talk(a, 0xA2, 3);
    CHECK(b->voice_n == 5);

    // ---- Lobby hears every channel under it, but not the other way ----
    peer_t *c = client(2, "Demo 3", false);
    pump(4, 1);
    CHECK(mumble_client_channel(c->c) == 1);
    talk(a, 0xA3, 4);
    CHECK(c->voice_n == 4);
    talk(c, 0xC1, 2);
    CHECK(a->voice_n == 0 && b->voice_n == 5);

    // ---- UDP: a station with a datagram path moves its voice off the tunnel ----
    peer_t *d = client(3, "Demo 4", true);
    pump(4, 1);
    pump(2, 6000);                                                  // the client pings over UDP
    CHECK(mumble_client_udp(d->c));
    join(d, "Lobby/Red");
    talk(a, 0xA4, 3);                                               // a (tunnel) -> d (UDP)
    CHECK(d->voice_n == 3 && d->voice_udp_n == 3);
    CHECK(d->last_voice[0] == 0xA4);
    talk(d, 0xD1, 3);                                               // d (UDP) -> a (tunnel), c (Lobby)
    CHECK(a->voice_n == 3 && a->last_voice[0] == 0xD1);
    CHECK(c->voice_n == 10);                                        // 4 + a's 3 + d's 3, all from under Lobby
    srv_user_info_t ui[8];
    int nu = srv_users(srv, ui, 8);
    CHECK(nu == 4);
    bool d_udp = false;
    for (int i = 0; i < nu; i++) if (!strcmp(ui[i].name, "Demo 4")) d_udp = ui[i].udp && ui[i].udp_good > 0 && !strcmp(ui[i].channel, "Lobby/Red")
                                                                     && ui[i].addr.ip == d->tcp.ip && ui[i].addr.port == d->tcp.port;
    CHECK(d_udp);

    // ---- the monitored channels: what a user in any of them would hear ----
    CHECK(srv_monitor(srv) == 0 && mon.n == 0);                     // none at create: nothing above reached it
    srv_set_monitor(srv, 1u << 3);                                  // Blue, where b is
    CHECK(srv_monitor(srv) == 1u << 3);
    talk(a, 0xA5, 2);                                               // Red: not Blue's
    CHECK(mon.n == 0);
    talk(b, 0xB1, 3);
    CHECK(mon.n == 3 && mon.lasts == 1 && mon.session == mumble_client_session(b->c));
    CHECK(mon.len == 40 && mon.first == 0xB1 && mon.seq > 0);
    srv_set_monitor(srv, 1u << 1);                                  // Lobby hears every channel under it
    talk(a, 0xA6, 2);
    talk(c, 0xC2, 2);
    CHECK(mon.n == 7 && mon.session == mumble_client_session(c->c) && mon.first == 0xC2);
    srv_set_monitor(srv, 1u << 2);                                  // Red, voice arriving over UDP
    talk(d, 0xD2, 2);
    CHECK(mon.n == 9 && mon.session == mumble_client_session(d->c) && mon.first == 0xD2);
    talk(c, 0xC3, 2);                                               // Red does not hear Lobby
    CHECK(mon.n == 9);
    srv_set_monitor(srv, 1u << 2 | 1u << 3);                        // Red and Blue together
    talk(b, 0xB2, 2);
    CHECK(mon.n == 11 && mon.first == 0xB2);
    srv_set_monitor(srv, 1u << 1 | 1u << 2);                        // Lobby and Red both hear Red: once each frame
    talk(d, 0xD4, 2);
    CHECK(mon.n == 13 && mon.first == 0xD4);
    srv_set_monitor(srv, 0xffffffffu);                              // ids that are not channels are dropped
    CHECK(srv_monitor(srv) == 0x3f);
    srv_set_monitor(srv, 0);
    talk(d, 0xD3, 2);
    CHECK(mon.n == 13);
    CHECK(a->voice_n == 9);                                         // d's three twos in Red reached a as usual

    // ---- broadcast: voice in a monitored channel reaches every channel ----
    {
        int na = a->voice_n, nb = b->voice_n, nc = c->voice_n, nd = d->voice_n, nm = mon.n;
        CHECK(!srv_broadcast(srv));
        srv_set_monitor(srv, 1u << 3);                              // the PA plays Blue
        srv_set_broadcast(srv, true);
        talk(b, 0xB5, 2);                                           // b in Blue: Red and Lobby hear it too, b not itself
        CHECK(a->voice_n == na + 2 && d->voice_n == nd + 2 && c->voice_n == nc + 2 && b->voice_n == nb);
        talk(a, 0xA7, 2);                                           // Red is not the PA's: as usual
        CHECK(b->voice_n == nb && d->voice_n == nd + 4 && c->voice_n == nc + 4);
        srv_set_monitor(srv, 1u << 1);                              // Lobby: Red heard through Lobby is not broadcast
        talk(a, 0xA8, 2);
        CHECK(b->voice_n == nb && c->voice_n == nc + 6);
        talk(c, 0xC5, 2);                                           // voice in Lobby itself is
        CHECK(a->voice_n == na + 4 && b->voice_n == nb + 2 && d->voice_n == nd + 8);
        srv_set_broadcast(srv, false);
        talk(c, 0xC6, 2);                                           // off: Lobby's voice stays in Lobby
        CHECK(a->voice_n == na + 4 && b->voice_n == nb + 2);
        CHECK(mon.n == nm + 8);                                     // the PA itself: Blue's two, then Lobby's six
        srv_set_monitor(srv, 0);
        mon.n = nm;                                                 // the counts below run on from before
    }

    // ---- editing the tree while running: every client is told ----
    {
        uint32_t id = 0;
        CHECK(srv_channel_add(srv, "Yard", &id) == NULL && id == 6);     // Red..Purple hold 2-5
        pump(3, 1);
        CHECK(srv_channel_count(srv) == 7);
        CHECK(srv_channel_path(srv, 6, path, sizeof path) && !strcmp(path, "Lobby/Yard"));
        CHECK(mumble_find_channel_path(a->c, "Lobby/Yard") == 6 && mumble_find_channel_path(d->c, "Lobby/Yard") == 6);
        CHECK(srv_channel_add(srv, "Red", NULL) != NULL);                // the rules of the configuration
        CHECK(srv_channel_add(srv, "Lobby", NULL) != NULL);
        CHECK(srv_channel_add(srv, "a/b", NULL) != NULL);
        CHECK(srv_channel_add(srv, "", NULL) != NULL);
        CHECK(srv_channel_add(srv, "0123456789012345678901234567890123", NULL) != NULL);
        CHECK(srv_channel_rename(srv, 6, "Siding") == NULL);
        pump(3, 1);
        CHECK(mumble_find_channel_path(a->c, "Lobby/Siding") == 6 && mumble_find_channel_path(a->c, "Lobby/Yard") < 0);
        CHECK(srv_channel_rename(srv, 2, "Blue") != NULL);
        CHECK(srv_channel_rename(srv, 1, "Siding") != NULL);
        CHECK(srv_channel_rename(srv, 7, "Spur") != NULL);              // not a channel
        CHECK(srv_channel_rename(srv, 0, "Red") == NULL);               // the root's name is in no path
        CHECK(srv_channel_rename(srv, 0, cfg.root) == NULL);

        join(b, "Lobby/Siding");                                     // removing a channel moves its users to Lobby
        int moves = srv_events[SRV_EVT_MOVE];
        srv_set_monitor(srv, 1u << 6 | 1u << 2);
        CHECK(srv_channel_remove(srv, 1) != NULL && srv_channel_remove(srv, 0) != NULL);
        CHECK(srv_channel_remove(srv, 6) == NULL);
        pump(3, 1);
        CHECK(mumble_client_channel(b->c) == 1);
        CHECK(srv_events[SRV_EVT_MOVE] == moves + 1);
        CHECK(mumble_find_channel_path(a->c, "Lobby/Siding") < 0 && !srv_channel_path(srv, 6, path, sizeof path));
        CHECK(srv_monitor(srv) == 1u << 2);
        CHECK(srv_channel_remove(srv, 6) != NULL);
        CHECK(srv_channel_add(srv, "Yard", &id) == NULL && id == 6);     // the free id again
        CHECK(srv_channel_remove(srv, 3) == NULL);                       // Blue: the others keep their ids
        CHECK(srv_channel_path(srv, 4, path, sizeof path) && !strcmp(path, "Lobby/Green"));
        CHECK(srv_channel_add(srv, "Blue", &id) == NULL && id == 3);
        CHECK(srv_channel_remove(srv, 6) == NULL);
        pump(3, 1);
        CHECK(srv_channel_count(srv) == 6 && mumble_channel_count(a->c) == 6);
        srv_set_monitor(srv, 0);
        join(b, "Lobby/Blue");
    }

    // ---- access tokens: a locked channel admits, and lets Lobby hear, only users with its code ----
    {
        CHECK(srv_channel_set_token(srv, 1, "yard") != NULL);          // Lobby cannot be locked
        CHECK(srv_channel_set_token(srv, 4, "ya,rd") != NULL);
        CHECK(srv_channel_set_token(srv, 4, "0123456789012345678901234567890123") != NULL);
        CHECK(srv_channel_set_token(srv, 9, "yard") != NULL);          // not a channel
        CHECK(srv_channel_set_token(srv, 4, "yard") == NULL);          // Green
        CHECK(!strcmp(srv_channel_token(srv, 4), "yard") && !strcmp(srv_channel_token(srv, 2), ""));
        CHECK(mumble_join_channel(a->c, 4) == MUMBLE_OK);               // a has no code: refused, stays in Red
        pump(3, 1);
        CHECK(mumble_client_channel(a->c) == 2);
        peer_t *e = client(5, "Demo 6", false);
        pump(4, 1);
        static const uint8_t both[] = { 0x1a, 5, 'o', 't', 'h', 'e', 'r', 0x1a, 4, 'y', 'a', 'r', 'd' };   // tokens: field 3, repeated
        raw_send(e, MT_AUTHENTICATE, both, sizeof both, 64);           // as desktop Mumble sends its token list after joining
        pump(2, 1);
        join(e, "Lobby/Green");
        int c_heard = c->voice_n, a_heard = a->voice_n, moves = srv_events[SRV_EVT_MOVE];
        srv_set_monitor(srv, 1u << 4);
        talk(e, 0xE1, 2);
        CHECK(c->voice_n == c_heard);                                   // Lobby hears all, but not a locked channel without its code
        CHECK(mon.n == 15 && mon.first == 0xE1);                        // the server's own monitor hears it
        srv_set_monitor(srv, 0);
        CHECK(srv_channel_set_token(srv, 2, "yard") == NULL);          // locking Red moves a and d, who lack the code, to Lobby
        pump(3, 1);
        CHECK(mumble_client_channel(a->c) == 1 && mumble_client_channel(d->c) == 1);
        CHECK(srv_events[SRV_EVT_MOVE] == moves + 2);
        join(e, "Lobby/Red");                                           // e has it
        talk(e, 0xE2, 2);
        CHECK(c->voice_n == c_heard && a->voice_n == a_heard);
        {                                                               // a new token list without the code: to Lobby
            static const uint8_t other[] = { 0x1a, 5, 'o', 't', 'h', 'e', 'r' }, yard[] = { 0x1a, 4, 'y', 'a', 'r', 'd' };   // field 3
            int moved = srv_events[SRV_EVT_MOVE];
            raw_send(e, MT_AUTHENTICATE, other, sizeof other, 64);     // as desktop Mumble sends when its list changes
            pump(3, 1);
            CHECK(mumble_client_channel(e->c) == 1 && srv_events[SRV_EVT_MOVE] == moved + 1);
            raw_send(e, MT_AUTHENTICATE, yard, sizeof yard, 64);
            pump(3, 1);
            join(e, "Lobby/Red");
            uint8_t many[(2 + 4) * (SRV_USER_TOKENS + 1)];             // "t00".."t15", then "yard": past the limit, ignored
            size_t nm = 0;
            for (int k = 0; k <= SRV_USER_TOKENS; k++) {
                many[nm++] = 0x1a; many[nm++] = 3;
                if (k < SRV_USER_TOKENS) { many[nm++] = 't'; many[nm++] = (uint8_t)('0' + k / 10); many[nm++] = (uint8_t)('0' + k % 10); }
                else { many[nm - 1] = 4; memcpy(many + nm, "yard", 4); nm += 4; }
            }
            raw_send(e, MT_AUTHENTICATE, many, nm, 64);
            pump(3, 1);
            CHECK(mumble_client_channel(e->c) == 1 && srv_events[SRV_EVT_MOVE] == moved + 3);   // out, back in, out
            CHECK(srv_channel_set_token(srv, 3, "t15") == NULL);       // the sixteenth counts
            join(e, "Lobby/Blue");
            CHECK(srv_channel_set_token(srv, 3, "") == NULL);
            raw_send(e, MT_AUTHENTICATE, yard, sizeof yard, 64);
            pump(3, 1);
            join(e, "Lobby/Red");
            moved = srv_events[SRV_EVT_MOVE] - 2;                       // keep the counts below as they were
            raw_send(e, MT_AUTHENTICATE, yard, 0, 64);                 // an empty list clears them, as a station sends it
            pump(3, 1);
            CHECK(mumble_client_channel(e->c) == 1 && srv_events[SRV_EVT_MOVE] == moved + 3);   // out, back in, out
            raw_send(e, MT_AUTHENTICATE, yard, sizeof yard, 64);
            pump(3, 1);
            join(e, "Lobby/Red");
        }
        CHECK(srv_channel_set_token(srv, 2, "") == NULL && srv_channel_set_token(srv, 4, "") == NULL);
        talk(e, 0xE3, 2);                                               // open again: Lobby hears Red
        CHECK(c->voice_n == c_heard + 2 && a->voice_n == a_heard + 2 && d->voice_n > 0);
        join(a, "Lobby/Red");
        join(d, "Lobby/Red");
        mumble_client_destroy(e->c);
        e->c = NULL;
        e->open = false;
        srv_conn_closed(srv, e->conn);
        pump(2, 1);
        CHECK(srv_user_count(srv) == 4);
    }

    // ---- the admin password: whoever presents it is admin, whatever the name ----
    {
        CHECK(admin_of("Demo 1") == 0);                                 // none set: nobody
        next_password = "signal box";
        peer_t *x = client(4, "Anyone", false);                         // a password but none set: not admin
        pump(4, 1);
        CHECK(admin_of("Anyone") == 0);
        drop(x);
        srv_set_admin_password(srv, "signal box");
        x = client(4, "Anyone", false);
        pump(4, 1);
        CHECK(mumble_client_state(x->c) == MUMBLE_READY && admin_of("Anyone") == 1);
        CHECK(admin_of("Demo 1") == 0);                                 // no password: joined, not admin
        srv_set_admin_password(srv, "signal box");                      // unchanged: keeps it
        CHECK(admin_of("Anyone") == 1);
        srv_set_admin_password(srv, "points");                          // changed: everyone loses it
        CHECK(admin_of("Anyone") == 0);
        drop(x);
        next_password = "Points";                                       // wrong (case counts): joins, not admin
        x = client(4, "Other", false);
        pump(4, 1);
        CHECK(mumble_client_state(x->c) == MUMBLE_READY && admin_of("Other") == 0);
        drop(x);
        next_password = "points";
        x = client(4, "Other", false);
        pump(4, 1);
        CHECK(admin_of("Other") == 1);
        srv_set_admin_password(srv, "");                                // removed
        CHECK(admin_of("Other") == 0);
        drop(x);
        next_password = NULL;
        CHECK(srv_user_count(srv) == 4);
    }

    // ---- the server list's ping ----
    {
        uint8_t q[12] = { 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8 };
        peers[7] = (peer_t){ .udp = { .ip = 0x0a0000ffu, .port = 9999 }, .udp_on = true };
        srv_udp(srv, &peers[7].udp, q, sizeof q);
        uint8_t r[64];
        CHECK(dq_get(&peers[7].uin, r, sizeof r) == 24);
        CHECK(r[1] == 1 && r[2] == 4 && !memcmp(r + 4, q + 4, 8));
        CHECK(r[15] == 4 && r[19] == 5);                            // 4 users of 5
        memset(&peers[7], 0, sizeof peers[7]);
    }

    // ---- a station's discovery probe: the reply names the server, its port and certificate ----
    {
        peers[7] = (peer_t){ .udp = { .ip = 0x0a0000feu, .port = 41000 }, .udp_on = true };
        uint8_t q[NTRK_PROBE_LEN], r[NTRK_REPLY_MAX];
        CHECK(ntrk_probe_encode(q, sizeof q, 0xBEEF) == sizeof q);
        srv_udp(srv, &peers[7].udp, q, sizeof q);
        int rn = dq_get(&peers[7].uin, r, sizeof r);
        ntrk_reply_t d;
        CHECK(rn > 0 && ntrk_reply_decode(r, (size_t)rn, &d));
        CHECK(d.nonce == 0xBEEF && d.port == 64738 && d.users == 4 && d.max_users == 5 && !strcmp(d.name, "ntrak"));
        CHECK(d.sha256[0] == 0x5A && d.sha256[31] == 0x5A);
        uint8_t junk[10] = "NTRK?";                                 // version 0: not a probe, no reply
        srv_udp(srv, &peers[7].udp, junk, sizeof junk);
        CHECK(dq_get(&peers[7].uin, r, sizeof r) == 0);
        memset(&peers[7], 0, sizeof peers[7]);
    }

    // ---- full: the sixth name is refused ----
    peer_t *e = client(4, "Demo 5", false);
    pump(4, 1);
    CHECK(mumble_client_state(e->c) == MUMBLE_READY);
    peer_t *f = client(5, "Demo 6", false);
    pump(4, 1);
    CHECK(f->rejects == 1);
    CHECK(mumble_client_state(f->c) != MUMBLE_READY);
    CHECK(srv_user_count(srv) == 5);
    mumble_client_destroy(f->c); f->c = NULL;
    pump(2, 1);

    // ---- the same name again replaces the old session ----
    uint32_t old = mumble_client_session(b->c);
    peer_t *b2 = client(6, "Demo 2", false);
    pump(4, 1);
    CHECK(mumble_client_state(b2->c) == MUMBLE_READY);
    CHECK(mumble_client_session(b2->c) != old);
    CHECK(mumble_client_state(b->c) != MUMBLE_READY);               // the old one was closed
    CHECK(mumble_user_name(a->c, old) == NULL);                     // and removed everywhere
    CHECK(srv_user_count(srv) == 5);
    mumble_client_destroy(b->c); b->c = NULL;
    pump(2, 1);

    // ---- a client that leaves ----
    mumble_client_destroy(e->c); e->c = NULL;
    peers[4].open = false;
    srv_conn_closed(srv, peers[4].conn);
    pump(2, 1);
    CHECK(srv_user_count(srv) == 4);

    // ---- raw: frames split byte by byte, an oversized message skipped ----
    peer_t *r = raw(4);
    uint8_t pl[3000];
    CHECK(raw_expect(r, MT_VERSION, NULL, 0) > 0);
    size_t n = enc_auth(pl, "Raw");
    raw_send(r, MT_AUTHENTICATE, pl, n, 1);
    int k = raw_expect(r, MT_SERVERSYNC, pl, sizeof pl);
    CHECK(k > 0);
    uint32_t raw_session = serversync_session(pl, k);
    CHECK(raw_session > 0);
    memset(pl, 0x55, sizeof pl);
    raw_send(r, MT_USERSTATE, pl, sizeof pl, 700);                  // over SRV_MSG_MAX: skipped unread
    { pb_writer_t w; uint8_t pp[16]; pb_w_init(&w, pp, sizeof pp); pb_w_varint(&w, 1, 77); raw_send(r, MT_PING, pp, w.len, 3); }
    k = raw_expect(r, MT_PING, pl, sizeof pl);
    CHECK(k > 0);
    { pb_reader_t rd; pb_field_t fd; pb_r_init(&rd, pl, (size_t)k); CHECK(pb_r_next(&rd, &fd) && fd.field == 1 && fd.varint == 77); }

    // ---- raw: making a channel is refused ----
    { pb_writer_t w; uint8_t pp[32]; pb_w_init(&w, pp, sizeof pp); pb_w_varint(&w, 2, 0); pb_w_string(&w, 3, "New");
      raw_send(r, MT_CHANNELSTATE, pp, w.len, 64); }
    CHECK(raw_expect(r, MT_PERMISSIONDENIED, NULL, 0) > 0);
    CHECK(srv_channel_count(srv) == 6);

    // ---- raw: text to Lobby reaches c, not a in Red ----
    { pb_writer_t w; uint8_t pp[64]; pb_w_init(&w, pp, sizeof pp); pb_w_varint(&w, 3, 1); pb_w_string(&w, 5, "hello");
      raw_send(r, MT_TEXTMESSAGE, pp, w.len, 64); }
    pump(2, 1);
    CHECK(c->texts == 1 && a->texts == 0);

    // ---- raw: loopback comes back to the talker, with its session ----
    {
        uint8_t v[32]; size_t o = 0;
        v[o++] = (uint8_t)((VOICE_OPUS << 5) | VOICE_TARGET_LOOPBACK);
        o += mvarint_encode(v + o, sizeof v - o, 10);
        o += mvarint_encode(v + o, sizeof v - o, 4);
        memcpy(v + o, "\x01\x02\x03\x04", 4); o += 4;
        raw_send(r, MT_UDPTUNNEL, v, o, 64);
        uint8_t back[64];
        k = raw_expect(r, MT_UDPTUNNEL, back, sizeof back);
        CHECK(k > 0 && (back[0] >> 5) == VOICE_OPUS);
        int64_t sess;
        CHECK(mvarint_decode(back + 1, (size_t)k - 1, &sess) && (uint32_t)sess == raw_session);
        CHECK(!memcmp(back + k - 4, "\x01\x02\x03\x04", 4));
    }
    CHECK(a->voice_n == 15);                                        // and nobody else heard it (9, 4 broadcast, 2 of e's from Lobby)

    // ---- silence: a connection that says nothing for 30 s is dropped ----
    clock_ms += 31000;
    srv_tick(srv);
    CHECK(peers[4].close_asked);
    peers[4].open = false;
    srv_conn_closed(srv, peers[4].conn);

    for (int i = 0; i < PEERS; i++) if (peers[i].c) mumble_client_destroy(peers[i].c);
    srv_destroy(srv);
    DONE();
}
