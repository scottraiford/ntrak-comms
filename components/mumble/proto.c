#include "proto.h"
#include "mumble_wire/pb.h"
#include <string.h>

static size_t finish(const pb_writer_t *w) { return w->overflow ? 0 : w->len; }

size_t proto_encode_version(uint8_t *buf, size_t cap, uint32_t version,
                            const char *release, const char *os, const char *os_version)
{
    pb_writer_t w; pb_w_init(&w, buf, cap);
    pb_w_varint(&w, 1, version);
    pb_w_string(&w, 2, release);
    pb_w_string(&w, 3, os);
    pb_w_string(&w, 4, os_version);
    return finish(&w);
}

size_t proto_encode_authenticate(uint8_t *buf, size_t cap, const char *username,
                                 const char *password, const char tokens[][MUMBLE_TOKEN_MAX], int n_tokens, bool opus)
{
    pb_writer_t w; pb_w_init(&w, buf, cap);
    if (username) pb_w_string(&w, 1, username);
    if (username && password && password[0]) pb_w_string(&w, 2, password);
    for (int i = 0; i < n_tokens; i++) pb_w_string(&w, 3, tokens[i]);
    if (username) pb_w_bool(&w, 5, opus);
    return finish(&w);
}

size_t proto_encode_ping(uint8_t *buf, size_t cap, uint64_t timestamp)
{
    pb_writer_t w; pb_w_init(&w, buf, cap);
    pb_w_varint(&w, 1, timestamp);
    return finish(&w);
}

size_t proto_encode_userstate_move(uint8_t *buf, size_t cap, uint32_t session, uint32_t channel_id)
{
    pb_writer_t w; pb_w_init(&w, buf, cap);
    pb_w_varint(&w, 1, session);
    pb_w_varint(&w, 5, channel_id);
    return finish(&w);
}

size_t proto_encode_cryptsetup(uint8_t *buf, size_t cap, const uint8_t *client_nonce)
{
    pb_writer_t w; pb_w_init(&w, buf, cap);
    if (client_nonce) pb_w_bytes(&w, 2, client_nonce, 16);
    return w.overflow ? 0 : w.len;      // an empty message is a valid resync request
}

// A decoder walks every field and keeps the ones it knows. `seen` lets a
// message with a required field (channel_id, session) reject its absence.

#define DECODE_BEGIN(p, n) pb_reader_t r; pb_field_t f; pb_r_init(&r, (p), (n)); while (pb_r_next(&r, &f)) { switch (f.field) {
#define DECODE_END() default: break; } } return !r.error;

bool proto_decode_version(const uint8_t *p, size_t n, proto_version_t *m)
{
    memset(m, 0, sizeof *m);
    DECODE_BEGIN(p, n)
    case 1: m->version = (uint32_t)f.varint; break;
    case 2: if (f.wire == 2) pb_copy_string(m->release, sizeof m->release, &f); break;
    DECODE_END()
}

bool proto_decode_reject(const uint8_t *p, size_t n, proto_reject_t *m)
{
    memset(m, 0, sizeof *m);
    DECODE_BEGIN(p, n)
    case 1: m->type = (uint32_t)f.varint; break;
    case 2: if (f.wire == 2) pb_copy_string(m->reason, sizeof m->reason, &f); break;
    DECODE_END()
}

bool proto_decode_serversync(const uint8_t *p, size_t n, proto_serversync_t *m)
{
    memset(m, 0, sizeof *m);
    DECODE_BEGIN(p, n)
    case 1: m->has_session = true; m->session = (uint32_t)f.varint; break;
    case 2: m->max_bandwidth = (uint32_t)f.varint; break;
    case 3: if (f.wire == 2) pb_copy_string(m->welcome, sizeof m->welcome, &f); break;
    DECODE_END()
}

bool proto_decode_channelstate(const uint8_t *p, size_t n, proto_channelstate_t *m)
{
    memset(m, 0, sizeof *m);
    bool seen = false;
    DECODE_BEGIN(p, n)
    case 1: seen = true; m->channel_id = (uint32_t)f.varint; break;
    case 2: m->has_parent = true; m->parent = (uint32_t)f.varint; break;
    case 3: if (f.wire == 2) { m->has_name = true; pb_copy_string(m->name, sizeof m->name, &f); } break;
    default: break; } }
    return !r.error && seen;
}

bool proto_decode_channelremove(const uint8_t *p, size_t n, proto_channelremove_t *m)
{
    memset(m, 0, sizeof *m);
    bool seen = false;
    DECODE_BEGIN(p, n)
    case 1: seen = true; m->channel_id = (uint32_t)f.varint; break;
    default: break; } }
    return !r.error && seen;
}

bool proto_decode_userstate(const uint8_t *p, size_t n, proto_userstate_t *m)
{
    memset(m, 0, sizeof *m);
    bool seen = false;
    DECODE_BEGIN(p, n)
    case 1: seen = true; m->session = (uint32_t)f.varint; break;
    case 3: if (f.wire == 2) { m->has_name = true; pb_copy_string(m->name, sizeof m->name, &f); } break;
    case 5: m->has_channel = true; m->channel_id = (uint32_t)f.varint; break;
    default: break; } }
    return !r.error && seen;
}

bool proto_decode_userremove(const uint8_t *p, size_t n, proto_userremove_t *m)
{
    memset(m, 0, sizeof *m);
    bool seen = false;
    DECODE_BEGIN(p, n)
    case 1: seen = true; m->session = (uint32_t)f.varint; break;
    default: break; } }
    return !r.error && seen;
}

bool proto_decode_permissiondenied(const uint8_t *p, size_t n, proto_permissiondenied_t *m)
{
    memset(m, 0, sizeof *m);
    DECODE_BEGIN(p, n)
    case 1: m->permission = (uint32_t)f.varint; break;
    case 2: m->channel_id = (uint32_t)f.varint; break;
    case 3: m->session = (uint32_t)f.varint; break;
    case 4: if (f.wire == 2) pb_copy_string(m->reason, sizeof m->reason, &f); break;
    case 5: m->has_type = true; m->type = (uint32_t)f.varint; break;
    DECODE_END()
}

static void copy16(uint8_t *dst, bool *has, const pb_field_t *f)
{
    if (f->wire == 2 && f->len == 16) { memcpy(dst, f->data, 16); *has = true; }
}

bool proto_decode_cryptsetup(const uint8_t *p, size_t n, proto_cryptsetup_t *m)
{
    memset(m, 0, sizeof *m);
    DECODE_BEGIN(p, n)
    case 1: copy16(m->key, &m->has_key, &f); break;
    case 2: copy16(m->client_nonce, &m->has_client_nonce, &f); break;
    case 3: copy16(m->server_nonce, &m->has_server_nonce, &f); break;
    DECODE_END()
}

bool proto_decode_codecversion(const uint8_t *p, size_t n, proto_codecversion_t *m)
{
    memset(m, 0, sizeof *m);
    DECODE_BEGIN(p, n)
    case 4: m->opus = f.varint != 0; break;
    DECODE_END()
}

bool proto_decode_textmessage(const uint8_t *p, size_t n, proto_textmessage_t *m)
{
    memset(m, 0, sizeof *m);
    DECODE_BEGIN(p, n)
    case 1: m->actor = (uint32_t)f.varint; break;
    case 5: if (f.wire == 2) pb_copy_string(m->message, sizeof m->message, &f); break;
    DECODE_END()
}
