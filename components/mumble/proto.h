#pragma once

// The subset of Mumble's control messages this client speaks, with encoders
// for what it sends and decoders for what it reads. Field numbers are from
// Mumble.proto; message types are the TCP frame type ids.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "mumble/mumble.h"

enum {
    MT_VERSION = 0, MT_UDPTUNNEL = 1, MT_AUTHENTICATE = 2, MT_PING = 3, MT_REJECT = 4,
    MT_SERVERSYNC = 5, MT_CHANNELREMOVE = 6, MT_CHANNELSTATE = 7, MT_USERREMOVE = 8,
    MT_USERSTATE = 9, MT_TEXTMESSAGE = 11, MT_PERMISSIONDENIED = 12, MT_CRYPTSETUP = 15,
    MT_CODECVERSION = 21, MT_SERVERCONFIG = 24,
};

// ---- encoders: return payload length, 0 if it did not fit ----
size_t proto_encode_version(uint8_t *buf, size_t cap, uint32_t version,
                            const char *release, const char *os, const char *os_version);
size_t proto_encode_authenticate(uint8_t *buf, size_t cap, const char *username,
                                 const char *password, bool opus);
size_t proto_encode_ping(uint8_t *buf, size_t cap, uint64_t timestamp);
size_t proto_encode_userstate_move(uint8_t *buf, size_t cap, uint32_t session, uint32_t channel_id);
size_t proto_encode_cryptsetup(uint8_t *buf, size_t cap, const uint8_t *client_nonce);   // NULL = resync request

// ---- decoders: return false on malformed input; absent fields leave has_* false ----
typedef struct { uint32_t version; char release[32]; } proto_version_t;
typedef struct { uint32_t type; char reason[64]; } proto_reject_t;
typedef struct { bool has_session; uint32_t session; uint32_t max_bandwidth;
                 char welcome[MUMBLE_WELCOME_MAX]; } proto_serversync_t;
typedef struct { uint32_t channel_id; bool has_parent; uint32_t parent;
                 bool has_name; char name[MUMBLE_NAME_MAX]; } proto_channelstate_t;
typedef struct { uint32_t channel_id; } proto_channelremove_t;
typedef struct { uint32_t session; bool has_name; char name[MUMBLE_NAME_MAX];
                 bool has_channel; uint32_t channel_id; } proto_userstate_t;
typedef struct { uint32_t session; } proto_userremove_t;
typedef struct { uint32_t permission; uint32_t channel_id; uint32_t session;
                 char reason[64]; bool has_type; uint32_t type; } proto_permissiondenied_t;
typedef struct { bool has_key; uint8_t key[16]; bool has_client_nonce; uint8_t client_nonce[16];
                 bool has_server_nonce; uint8_t server_nonce[16]; } proto_cryptsetup_t;
typedef struct { bool opus; } proto_codecversion_t;
typedef struct { uint32_t actor; char message[128]; } proto_textmessage_t;

bool proto_decode_version(const uint8_t *p, size_t n, proto_version_t *m);
bool proto_decode_reject(const uint8_t *p, size_t n, proto_reject_t *m);
bool proto_decode_serversync(const uint8_t *p, size_t n, proto_serversync_t *m);
bool proto_decode_channelstate(const uint8_t *p, size_t n, proto_channelstate_t *m);
bool proto_decode_channelremove(const uint8_t *p, size_t n, proto_channelremove_t *m);
bool proto_decode_userstate(const uint8_t *p, size_t n, proto_userstate_t *m);
bool proto_decode_userremove(const uint8_t *p, size_t n, proto_userremove_t *m);
bool proto_decode_permissiondenied(const uint8_t *p, size_t n, proto_permissiondenied_t *m);
bool proto_decode_cryptsetup(const uint8_t *p, size_t n, proto_cryptsetup_t *m);
bool proto_decode_codecversion(const uint8_t *p, size_t n, proto_codecversion_t *m);
bool proto_decode_textmessage(const uint8_t *p, size_t n, proto_textmessage_t *m);
