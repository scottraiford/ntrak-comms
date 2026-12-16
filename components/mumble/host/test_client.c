// The client state machine against a scripted in-memory transport: no
// network, no TLS, no server. Exercises the handshake, partial-update
// merging, self-resolution after ServerSync, join confirmation, voice in and
// out, oversized-message skipping, Reject, the ping timer and liveness.

#include "check.h"
#include "mumble/mumble.h"
#include "mumble_wire/mvarint.h"
#include "mumble_wire/pb.h"
#include "proto.h"
#include <string.h>

// ---- memory transport ----
typedef struct {
    uint8_t in[32768]; size_t in_len, in_pos;
    uint8_t out[32768]; size_t out_len;
    bool connected;
} mem_t;
static mem_t mem;

static int m_connect(void *ctx, const char *host, uint16_t port) { (void)host; (void)port; mem.connected = true; return 0; }
static int m_read(void *ctx, void *buf, size_t len, uint32_t timeout_ms)
{
    size_t avail = mem.in_len - mem.in_pos;
    if (!avail) return 0;
    size_t n = avail < len ? avail : len;
    memcpy(buf, mem.in + mem.in_pos, n); mem.in_pos += n;
    return (int)n;
}
static int m_write(void *ctx, const void *buf, size_t len)
{
    CHECK(mem.out_len + len <= sizeof mem.out);
    memcpy(mem.out + mem.out_len, buf, len); mem.out_len += len;
    return 0;
}
static void m_close(void *ctx) { mem.connected = false; }
static const mumble_transport_t tr = { .ctx = &mem, .connect = m_connect, .read = m_read, .write = m_write, .close = m_close };

static void feed(uint16_t type, const uint8_t *payload, size_t len)
{
    uint8_t h[6] = { type >> 8, type, len >> 24, len >> 16, len >> 8, len };
    CHECK(mem.in_len + 6 + len <= sizeof mem.in);
    memcpy(mem.in + mem.in_len, h, 6); mem.in_len += 6;
    memcpy(mem.in + mem.in_len, payload, len); mem.in_len += len;
}

// Pops one frame from the client's output; returns payload length or -1.
static int pop_out(uint16_t *type, uint8_t *payload, size_t cap)
{
    static size_t pos = 0;
    if (mem.out_len - pos < 6) return -1;
    const uint8_t *h = mem.out + pos;
    *type = (h[0] << 8) | h[1];
    size_t len = ((size_t)h[2] << 24) | (h[3] << 16) | (h[4] << 8) | h[5];
    CHECK(len <= cap);
    memcpy(payload, h + 6, len);
    pos += 6 + len;
    return (int)len;
}

// ---- fake clock and event capture ----
static uint32_t clock_ms = 1000;
static uint32_t now_ms(void) { return clock_ms; }

#define MAX_EV 64
static mumble_event_t evs[MAX_EV]; static char ev_str[MAX_EV][64]; static int ev_n;
static uint8_t last_voice[64]; static size_t last_voice_len;
static void on_event(void *user, const mumble_event_t *ev)
{
    CHECK(ev_n < MAX_EV);
    evs[ev_n] = *ev;
    const char *s = NULL;
    switch (ev->kind) {
    case MUMBLE_EVT_CHANNEL: s = ev->channel.name; break;
    case MUMBLE_EVT_USER: s = ev->user.name; break;
    case MUMBLE_EVT_SERVER_SYNC: s = ev->sync.welcome; break;
    case MUMBLE_EVT_REJECT: s = ev->reject.reason; break;
    case MUMBLE_EVT_VOICE: last_voice_len = ev->voice.len < sizeof last_voice ? ev->voice.len : sizeof last_voice;
                           memcpy(last_voice, ev->voice.data, last_voice_len); break;
    default: break;
    }
    if (s) strncpy(ev_str[ev_n], s, 63);
    ev_n++;
}
static int count(mumble_evt_kind_t k) { int c = 0; for (int i = 0; i < ev_n; i++) if (evs[i].kind == k) c++; return c; }
static const mumble_event_t *last(mumble_evt_kind_t k) { for (int i = ev_n - 1; i >= 0; i--) if (evs[i].kind == k) return &evs[i]; return NULL; }

static const uint8_t pinned_fp[32] = { 0xd4, 0xc1 };
static const uint8_t *pinned_fp_fn(void *ctx) { return pinned_fp; }

static uint8_t pb[512]; static pb_writer_t w;
#define MSG(type) do { feed(type, pb, w.len); } while (0)

int main(void)
{
    mumble_client_t *c;
    mumble_config_t cfg = { .host = "test", .username = "me", .now_ms = now_ms, .on_event = on_event };
    CHECK(mumble_client_create(&c, &cfg, &tr, NULL) == MUMBLE_OK);
    CHECK(mumble_client_state(c) == MUMBLE_DISCONNECTED);
    CHECK(mumble_client_poll(c, 0) == MUMBLE_ERR_STATE);

    // ---- connect: Version then Authenticate go out ----
    CHECK(mumble_client_connect(c) == MUMBLE_OK);
    CHECK(mumble_client_state(c) == MUMBLE_AUTHENTICATING);
    uint16_t type; uint8_t payload[512]; int n;
    n = pop_out(&type, payload, sizeof payload); CHECK(n > 0 && type == MT_VERSION);
    proto_version_t ver; CHECK(proto_decode_version(payload, n, &ver)); CHECK(ver.version == 0x010204);
    n = pop_out(&type, payload, sizeof payload); CHECK(n > 0 && type == MT_AUTHENTICATE);
    pb_reader_t r; pb_field_t f; pb_r_init(&r, payload, n);
    CHECK(pb_r_next(&r, &f) && f.field == 1 && f.len == 2 && !memcmp(f.data, "me", 2));
    CHECK(pb_r_next(&r, &f) && f.field == 5 && f.varint == 1);   // opus
    CHECK(pop_out(&type, payload, sizeof payload) < 0);

    // ---- the handshake the real server sends, in its order ----
    pb_w_init(&w, pb, sizeof pb); pb_w_varint(&w, 1, 0x010204); pb_w_string(&w, 2, "0.2.20"); MSG(MT_VERSION);
    uint8_t k16[16] = { 1 };
    pb_w_init(&w, pb, sizeof pb); pb_w_bytes(&w, 1, k16, 16); pb_w_bytes(&w, 2, k16, 16); pb_w_bytes(&w, 3, k16, 16); MSG(MT_CRYPTSETUP);
    pb_w_init(&w, pb, sizeof pb); pb_w_bool(&w, 4, true); MSG(MT_CODECVERSION);
    pb_w_init(&w, pb, sizeof pb); pb_w_varint(&w, 1, 0); pb_w_string(&w, 3, "Root"); MSG(MT_CHANNELSTATE);
    pb_w_init(&w, pb, sizeof pb); pb_w_varint(&w, 1, 1); pb_w_varint(&w, 2, 0); pb_w_string(&w, 3, "Lobby"); MSG(MT_CHANNELSTATE);
    pb_w_init(&w, pb, sizeof pb); pb_w_varint(&w, 1, 2); pb_w_varint(&w, 2, 1); pb_w_string(&w, 3, "Red"); MSG(MT_CHANNELSTATE);
    pb_w_init(&w, pb, sizeof pb); pb_w_varint(&w, 1, 1); pb_w_varint(&w, 2, 0); MSG(MT_CHANNELSTATE);   // partial: no name
    pb_w_init(&w, pb, sizeof pb); pb_w_varint(&w, 1, 7); pb_w_string(&w, 3, "Scott"); pb_w_varint(&w, 5, 1); MSG(MT_USERSTATE);
    pb_w_init(&w, pb, sizeof pb); pb_w_varint(&w, 1, 9); pb_w_string(&w, 3, "me"); pb_w_varint(&w, 5, 1); MSG(MT_USERSTATE);   // us, before we know it
    CHECK(mumble_client_poll(c, 0) == MUMBLE_OK);
    CHECK(mumble_client_state(c) == MUMBLE_AUTHENTICATING);   // no ServerSync yet
    CHECK(count(MUMBLE_EVT_SELF_CHANNEL) == 0);
    CHECK(!strcmp(mumble_channel_name(c, 1), "Lobby"));       // the partial update did not erase the name
    CHECK(mumble_find_channel(c, "Red") == 2);
    CHECK(mumble_client_opus(c));

    pb_w_init(&w, pb, sizeof pb); pb_w_varint(&w, 1, 9); pb_w_varint(&w, 2, 72000); pb_w_string(&w, 3, "hi"); MSG(MT_SERVERSYNC);
    CHECK(mumble_client_poll(c, 0) == MUMBLE_OK);
    CHECK(mumble_client_state(c) == MUMBLE_READY);
    CHECK(mumble_client_session(c) == 9);
    CHECK(mumble_client_channel(c) == 1);                      // resolved from the earlier UserState
    CHECK(count(MUMBLE_EVT_SELF_CHANNEL) == 1 && last(MUMBLE_EVT_SELF_CHANNEL)->self_channel.channel == 1);
    CHECK(!strcmp(mumble_user_name(c, 7), "Scott"));
    // channel paths through the tree
    { char path[64];
      CHECK(mumble_channel_path(c, 0, path, sizeof path) && !strcmp(path, "/"));
      CHECK(mumble_channel_path(c, 1, path, sizeof path) && !strcmp(path, "Lobby"));
      CHECK(mumble_channel_path(c, 2, path, sizeof path) && !strcmp(path, "Lobby/Red"));
      CHECK(mumble_find_channel_path(c, "/") == 0);
      CHECK(mumble_find_channel_path(c, "Lobby/Red") == 2);
      CHECK(mumble_find_channel_path(c, "Red") == 2);          // a bare name matches anywhere
      CHECK(mumble_find_channel_path(c, "Lobby/Nope") == -1);
      CHECK(mumble_find_channel_path(c, "") == -1);
      CHECK(mumble_channel_count(c) == 3); }
    // events arrived in a usable order: sync, then READY, then self channel
    { int i_sync = -1, i_ready = -1, i_self = -1;
      for (int i = 0; i < ev_n; i++) {
          if (evs[i].kind == MUMBLE_EVT_SERVER_SYNC) i_sync = i;
          if (evs[i].kind == MUMBLE_EVT_STATE && evs[i].state.state == MUMBLE_READY) i_ready = i;
          if (evs[i].kind == MUMBLE_EVT_SELF_CHANNEL) i_self = i;
      }
      CHECK(i_sync >= 0 && i_sync < i_ready && i_ready < i_self); }

    // ---- join: UserState out, confirmation in ----
    CHECK(mumble_join_channel(c, 2) == MUMBLE_OK);
    n = pop_out(&type, payload, sizeof payload); CHECK(n > 0 && type == MT_USERSTATE);
    proto_userstate_t us; CHECK(proto_decode_userstate(payload, n, &us));
    CHECK(us.session == 9 && us.has_channel && us.channel_id == 2);
    CHECK(mumble_client_channel(c) == 1);                      // not moved until the server says so
    pb_w_init(&w, pb, sizeof pb); pb_w_varint(&w, 1, 9); pb_w_varint(&w, 5, 2); MSG(MT_USERSTATE);
    CHECK(mumble_client_poll(c, 0) == MUMBLE_OK);
    CHECK(mumble_client_channel(c) == 2);
    CHECK(count(MUMBLE_EVT_SELF_CHANNEL) == 2);

    // ---- voice in: legacy framing from session 7 ----
    { uint8_t v[64]; size_t p = 0;
      v[p++] = (4 << 5) | 0;
      p += mvarint_encode(v + p, sizeof v - p, 7);
      p += mvarint_encode(v + p, sizeof v - p, 10);
      p += mvarint_encode(v + p, sizeof v - p, 5 | 0x2000);  // 5 bytes, last
      memcpy(v + p, "hello", 5); p += 5;
      float pos[3] = { 1, 2, 3 }; memcpy(v + p, pos, 12); p += 12;   // positional audio, ignored
      feed(MT_UDPTUNNEL, v, p); }
    CHECK(mumble_client_poll(c, 0) == MUMBLE_OK);
    CHECK(count(MUMBLE_EVT_VOICE) == 1);
    { const mumble_event_t *e = last(MUMBLE_EVT_VOICE);
      CHECK(e->voice.session == 7 && e->voice.sequence == 10 && e->voice.len == 5 && e->voice.last && e->voice.target == 0);
      CHECK(last_voice_len == 5 && !memcmp(last_voice, "hello", 5)); }

    // ---- voice out ----
    CHECK(mumble_send_voice(c, (const uint8_t *)"abc", 3, 42, false) == MUMBLE_OK);
    n = pop_out(&type, payload, sizeof payload); CHECK(n > 0 && type == MT_UDPTUNNEL);
    { size_t p = 0; int64_t x;
      CHECK(payload[p++] == (4 << 5));
      p += mvarint_decode(payload + p, n - p, &x); CHECK(x == 42);
      p += mvarint_decode(payload + p, n - p, &x); CHECK(x == 3);             // no last bit
      CHECK(p + 3 == (size_t)n && !memcmp(payload + p, "abc", 3)); }
    CHECK(mumble_send_voice(c, (const uint8_t *)"abc", 3, 44, true) == MUMBLE_OK);
    n = pop_out(&type, payload, sizeof payload);
    { size_t p = 1; int64_t x; p += mvarint_decode(payload + p, n - p, &x); mvarint_decode(payload + p, n - p, &x); CHECK(x == (3 | 0x2000)); }
    CHECK(mumble_send_voice(c, NULL, 0, 0, false) == MUMBLE_ERR_ARG);

    // ---- oversized message is skipped, the one after it still parses ----
    { static uint8_t big[9000]; memset(big, 0xEE, sizeof big);
      feed(MT_TEXTMESSAGE, big, sizeof big);
      pb_w_init(&w, pb, sizeof pb); pb_w_varint(&w, 1, 7); pb_w_string(&w, 5, "after"); MSG(MT_TEXTMESSAGE); }
    int before = count(MUMBLE_EVT_TEXT);
    for (int i = 0; i < 8; i++) CHECK(mumble_client_poll(c, 0) == MUMBLE_OK);   // arrives across several reads
    CHECK(count(MUMBLE_EVT_TEXT) == before + 1);
    CHECK(mumble_client_state(c) == MUMBLE_READY);

    // ---- a split frame: header in one read, body in the next ----
    { pb_w_init(&w, pb, sizeof pb); pb_w_varint(&w, 1, 3); pb_w_varint(&w, 2, 1); pb_w_string(&w, 3, "Blue");
      uint8_t h[6] = { 0, MT_CHANNELSTATE, 0, 0, 0, (uint8_t)w.len };
      memcpy(mem.in + mem.in_len, h, 6); mem.in_len += 6;
      CHECK(mumble_client_poll(c, 0) == MUMBLE_OK);
      CHECK(mumble_find_channel(c, "Blue") == -1);
      memcpy(mem.in + mem.in_len, pb, w.len); mem.in_len += w.len;
      CHECK(mumble_client_poll(c, 0) == MUMBLE_OK);
      CHECK(mumble_find_channel(c, "Blue") == 3); }

    // ---- ping timer ----
    size_t out_before = mem.out_len;
    clock_ms += 4000; CHECK(mumble_client_poll(c, 0) == MUMBLE_OK); CHECK(mem.out_len == out_before);
    clock_ms += 1500; CHECK(mumble_client_poll(c, 0) == MUMBLE_OK);
    n = pop_out(&type, payload, sizeof payload); CHECK(n > 0 && type == MT_PING);

    // ---- liveness: silence for longer than liveness_ms drops the connection ----
    clock_ms += 31000;
    CHECK(mumble_client_poll(c, 0) == MUMBLE_ERR_TIMEOUT);
    CHECK(mumble_client_state(c) == MUMBLE_DISCONNECTED);
    CHECK(last(MUMBLE_EVT_STATE)->state.error == MUMBLE_ERR_TIMEOUT);
    CHECK(!mem.connected);
    CHECK(mumble_find_channel(c, "Red") == -1);          // tables cleared

    // ---- reconnect, then Reject ----
    mem.in_len = mem.in_pos = 0;
    CHECK(mumble_client_connect(c) == MUMBLE_OK);
    pb_w_init(&w, pb, sizeof pb); pb_w_varint(&w, 1, 3); pb_w_string(&w, 2, "Wrong password"); MSG(MT_REJECT);
    CHECK(mumble_client_poll(c, 0) == MUMBLE_ERR_STATE);
    CHECK(mumble_client_state(c) == MUMBLE_DISCONNECTED);
    CHECK(last(MUMBLE_EVT_STATE)->state.error == MUMBLE_ERR_REJECTED);
    CHECK(count(MUMBLE_EVT_REJECT) == 1 && !strcmp(ev_str[ev_n - 2], "Wrong password"));

    // ---- a transport that closes mid-session ----
    mem.in_len = mem.in_pos = 0;
    CHECK(mumble_client_connect(c) == MUMBLE_OK);
    pb_w_init(&w, pb, sizeof pb); pb_w_varint(&w, 1, 9); MSG(MT_SERVERSYNC);
    CHECK(mumble_client_poll(c, 0) == MUMBLE_OK && mumble_client_state(c) == MUMBLE_READY);
    CHECK(mumble_client_channel(c) == -1);                     // never saw our own UserState

    // ---- access tokens: a change while connected goes out at once, as a tokens-only Authenticate ----
    while (pop_out(&type, payload, sizeof payload) >= 0) {}
    static const char *const toks[] = { "yard", "", "east" };    // an empty one is skipped
    CHECK(mumble_set_tokens(c, toks, 3) == MUMBLE_OK);
    n = pop_out(&type, payload, sizeof payload); CHECK(n > 0 && type == MT_AUTHENTICATE);
    pb_r_init(&r, payload, n);
    CHECK(pb_r_next(&r, &f) && f.field == 3 && f.len == 4 && !memcmp(f.data, "yard", 4));
    CHECK(pb_r_next(&r, &f) && f.field == 3 && f.len == 4 && !memcmp(f.data, "east", 4));
    CHECK(!pb_r_next(&r, &f));                                 // no username, no opus: only the list
    CHECK(mumble_set_tokens(c, NULL, 0) == MUMBLE_OK);         // cleared: an empty Authenticate says so
    CHECK(pop_out(&type, payload, sizeof payload) == 0 && type == MT_AUTHENTICATE);
    // the next connection signs in with the current list; a change while signing in follows ServerSync
    mumble_client_disconnect(c);
    CHECK(mumble_set_tokens(c, toks, 1) == MUMBLE_OK);
    CHECK(pop_out(&type, payload, sizeof payload) < 0);        // not connected: kept, nothing sent
    mem.in_len = mem.in_pos = 0;
    CHECK(mumble_client_connect(c) == MUMBLE_OK);
    n = pop_out(&type, payload, sizeof payload); CHECK(type == MT_VERSION);
    n = pop_out(&type, payload, sizeof payload); CHECK(n > 0 && type == MT_AUTHENTICATE);
    pb_r_init(&r, payload, n);
    CHECK(pb_r_next(&r, &f) && f.field == 1);
    CHECK(pb_r_next(&r, &f) && f.field == 3 && f.len == 4 && !memcmp(f.data, "yard", 4));
    CHECK(pb_r_next(&r, &f) && f.field == 5);
    CHECK(mumble_set_tokens(c, toks + 2, 1) == MUMBLE_OK);     // "east", while AUTHENTICATING
    CHECK(pop_out(&type, payload, sizeof payload) < 0);
    pb_w_init(&w, pb, sizeof pb); pb_w_varint(&w, 1, 9); MSG(MT_SERVERSYNC);
    CHECK(mumble_client_poll(c, 0) == MUMBLE_OK && mumble_client_state(c) == MUMBLE_READY);
    n = pop_out(&type, payload, sizeof payload); CHECK(n > 0 && type == MT_AUTHENTICATE);
    pb_r_init(&r, payload, n);
    CHECK(pb_r_next(&r, &f) && f.field == 3 && f.len == 4 && !memcmp(f.data, "east", 4));
    CHECK(!pb_r_next(&r, &f));

    // ---- pinning ----
    mumble_client_destroy(c);
    mumble_transport_t tr2 = tr; tr2.peer_cert_sha256 = pinned_fp_fn;
    cfg.cert_sha256_hex = "d4c1000000000000000000000000000000000000000000000000000000000000";
    CHECK(mumble_client_create(&c, &cfg, &tr2, NULL) == MUMBLE_OK);
    CHECK(mumble_client_connect(c) == MUMBLE_OK);
    mumble_client_disconnect(c);
    mumble_client_destroy(c);
    cfg.cert_sha256_hex = "D4C2000000000000000000000000000000000000000000000000000000000000";
    CHECK(mumble_client_create(&c, &cfg, &tr2, NULL) == MUMBLE_OK);
    CHECK(mumble_client_connect(c) == MUMBLE_ERR_CERT);
    CHECK(!mem.connected);
    mumble_client_destroy(c);
    cfg.cert_sha256_hex = "short";
    CHECK(mumble_client_create(&c, &cfg, &tr2, NULL) == MUMBLE_ERR_ARG);
    DONE();
}
