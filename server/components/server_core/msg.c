#include "msg.h"
#include "mumble_wire/pb.h"
#include <string.h>

static size_t done(const pb_writer_t *w) { return w->overflow ? 0 : w->len; }

size_t msg_version(uint8_t *b, size_t cap, uint32_t version, const char *release, const char *os, const char *os_version)
{
    pb_writer_t w; pb_w_init(&w, b, cap);
    pb_w_varint(&w, 1, version);
    pb_w_string(&w, 2, release);
    if (os) pb_w_string(&w, 3, os);
    if (os_version) pb_w_string(&w, 4, os_version);
    return done(&w);
}

size_t msg_cryptsetup(uint8_t *b, size_t cap, const uint8_t *key, const uint8_t *client_nonce, const uint8_t *server_nonce)
{
    pb_writer_t w; pb_w_init(&w, b, cap);
    if (key) pb_w_bytes(&w, 1, key, 16);
    if (client_nonce) pb_w_bytes(&w, 2, client_nonce, 16);
    if (server_nonce) pb_w_bytes(&w, 3, server_nonce, 16);
    return done(&w);
}

// alpha and beta are CELT bitstream versions, required fields; Opus is the
// only codec this server carries, so they name the CELT 0.7.0 every client
// knows and prefer_alpha is true, as Mumble's own server sends them.
size_t msg_codecversion(uint8_t *b, size_t cap)
{
    pb_writer_t w; pb_w_init(&w, b, cap);
    pb_w_varint(&w, 1, (uint64_t)(int64_t)-2147483637);
    pb_w_varint(&w, 2, 0);
    pb_w_bool(&w, 3, true);
    pb_w_bool(&w, 4, true);
    return done(&w);
}

size_t msg_channelstate(uint8_t *b, size_t cap, uint32_t id, bool has_parent, uint32_t parent, const char *name, int32_t position)
{
    pb_writer_t w; pb_w_init(&w, b, cap);
    pb_w_varint(&w, 1, id);
    if (has_parent) pb_w_varint(&w, 2, parent);
    pb_w_string(&w, 3, name);
    pb_w_varint(&w, 9, (uint64_t)(int64_t)position);
    return done(&w);
}

size_t msg_channelremove(uint8_t *b, size_t cap, uint32_t id)
{
    pb_writer_t w; pb_w_init(&w, b, cap);
    pb_w_varint(&w, 1, id);
    return done(&w);
}

size_t msg_userstate(uint8_t *b, size_t cap, const msg_userstate_t *m)
{
    pb_writer_t w; pb_w_init(&w, b, cap);
    pb_w_varint(&w, 1, m->session);
    if (m->has_actor) pb_w_varint(&w, 2, m->actor);
    if (m->name) pb_w_string(&w, 3, m->name);
    if (m->has_channel) pb_w_varint(&w, 5, m->channel);
    if (m->has_self_mute) pb_w_bool(&w, 9, m->self_mute);
    if (m->has_self_deaf) pb_w_bool(&w, 10, m->self_deaf);
    return done(&w);
}

size_t msg_serversync(uint8_t *b, size_t cap, uint32_t session, uint32_t max_bandwidth, const char *welcome, uint64_t permissions)
{
    pb_writer_t w; pb_w_init(&w, b, cap);
    pb_w_varint(&w, 1, session);
    pb_w_varint(&w, 2, max_bandwidth);
    pb_w_string(&w, 3, welcome);
    pb_w_varint(&w, 4, permissions);
    return done(&w);
}

size_t msg_serverconfig(uint8_t *b, size_t cap, uint32_t max_bandwidth, uint32_t message_length, uint32_t max_users)
{
    pb_writer_t w; pb_w_init(&w, b, cap);
    pb_w_varint(&w, 1, max_bandwidth);
    pb_w_bool(&w, 3, false);                 // allow_html
    pb_w_varint(&w, 4, message_length);
    pb_w_varint(&w, 5, 0);                   // image_message_length: no images
    pb_w_varint(&w, 6, max_users);
    return done(&w);
}

size_t msg_ping(uint8_t *b, size_t cap, uint64_t timestamp, uint32_t good, uint32_t late, uint32_t lost, uint32_t resync)
{
    pb_writer_t w; pb_w_init(&w, b, cap);
    pb_w_varint(&w, 1, timestamp);
    pb_w_varint(&w, 2, good);
    pb_w_varint(&w, 3, late);
    pb_w_varint(&w, 4, lost);
    pb_w_varint(&w, 5, resync);
    return done(&w);
}

size_t msg_reject(uint8_t *b, size_t cap, uint32_t type, const char *reason)
{
    pb_writer_t w; pb_w_init(&w, b, cap);
    pb_w_varint(&w, 1, type);
    pb_w_string(&w, 2, reason);
    return done(&w);
}

size_t msg_userremove(uint8_t *b, size_t cap, uint32_t session, const char *reason)
{
    pb_writer_t w; pb_w_init(&w, b, cap);
    pb_w_varint(&w, 1, session);
    if (reason) pb_w_string(&w, 3, reason);
    return done(&w);
}

size_t msg_permissiondenied(uint8_t *b, size_t cap, uint32_t type, uint32_t permission, uint32_t channel,
                            uint32_t session, const char *reason)
{
    pb_writer_t w; pb_w_init(&w, b, cap);
    if (permission) pb_w_varint(&w, 1, permission);
    pb_w_varint(&w, 2, channel);
    pb_w_varint(&w, 3, session);
    if (reason) pb_w_string(&w, 4, reason);
    pb_w_varint(&w, 5, type);
    return done(&w);
}

size_t msg_permissionquery(uint8_t *b, size_t cap, uint32_t channel, uint32_t permissions)
{
    pb_writer_t w; pb_w_init(&w, b, cap);
    pb_w_varint(&w, 1, channel);
    pb_w_varint(&w, 2, permissions);
    return done(&w);
}

// ---------------------------------------------------------------- decoders

bool msg_decode_version(const uint8_t *p, size_t n, uint32_t *version)
{
    pb_reader_t r; pb_field_t f; pb_r_init(&r, p, n);
    *version = 0;
    while (pb_r_next(&r, &f)) if (f.field == 1 && f.wire == 0) *version = (uint32_t)f.varint;
    return !r.error;
}

uint32_t msg_token_hash(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    while (n--) { h ^= *p++; h *= 16777619u; }
    return h;
}

bool msg_decode_authenticate(const uint8_t *p, size_t n, msg_auth_t *m)
{
    pb_reader_t r; pb_field_t f; pb_r_init(&r, p, n);
    memset(m, 0, sizeof *m);
    while (pb_r_next(&r, &f)) {
        if (f.field == 1 && f.wire == 2) {
            m->name_too_long = f.len >= SRV_NAME_MAX;
            pb_copy_string(m->username, sizeof m->username, &f);
        } else if (f.field == 2 && f.wire == 2) {     // the server password: here, the admin password
            m->password_too_long = f.len >= SRV_PASSWORD_MAX;
            pb_copy_string(m->password, sizeof m->password, &f);
        } else if (f.field == 3 && f.wire == 2) {     // tokens, repeated
            if (m->n_tokens < SRV_USER_TOKENS) m->token_hash[m->n_tokens++] = msg_token_hash(f.data, f.len);
        } else if (f.field == 5 && f.wire == 0) {
            m->opus = f.varint != 0;
        }
    }
    return !r.error;
}

bool msg_decode_ping(const uint8_t *p, size_t n, uint64_t *timestamp)
{
    pb_reader_t r; pb_field_t f; pb_r_init(&r, p, n);
    *timestamp = 0;
    while (pb_r_next(&r, &f)) if (f.field == 1 && f.wire == 0) *timestamp = f.varint;
    return !r.error;
}

bool msg_decode_userstate(const uint8_t *p, size_t n, msg_userstate_in_t *m)
{
    pb_reader_t r; pb_field_t f; pb_r_init(&r, p, n);
    memset(m, 0, sizeof *m);
    while (pb_r_next(&r, &f)) {
        if (f.wire != 0) continue;
        switch (f.field) {
        case 1:  m->has_session = true;   m->session = (uint32_t)f.varint; break;
        case 5:  m->has_channel = true;   m->channel = (uint32_t)f.varint; break;
        case 9:  m->has_self_mute = true; m->self_mute = f.varint != 0; break;
        case 10: m->has_self_deaf = true; m->self_deaf = f.varint != 0; break;
        default: break;
        }
    }
    return !r.error;
}

bool msg_decode_cryptsetup(const uint8_t *p, size_t n, msg_cryptsetup_in_t *m)
{
    pb_reader_t r; pb_field_t f; pb_r_init(&r, p, n);
    memset(m, 0, sizeof *m);
    while (pb_r_next(&r, &f)) {
        if (f.field == 2 && f.wire == 2 && f.len == 16) {
            memcpy(m->client_nonce, f.data, 16);
            m->has_client_nonce = true;
        }
    }
    return !r.error;
}

bool msg_decode_permissionquery(const uint8_t *p, size_t n, uint32_t *channel)
{
    pb_reader_t r; pb_field_t f; pb_r_init(&r, p, n);
    *channel = 0;
    while (pb_r_next(&r, &f)) if (f.field == 1 && f.wire == 0) *channel = (uint32_t)f.varint;
    return !r.error;
}
