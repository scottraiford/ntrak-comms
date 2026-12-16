#pragma once

// The server's side of the control messages: encoders for what it sends,
// decoders for what it reads. Field numbers are Mumble.proto's (the client's
// proto.c uses the same ones from the other side). Encoders return the payload
// length, 0 if it did not fit.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "server_core/server.h"

// Permission bits (Mumble's ChanACL).
#define PERM_TRAVERSE     0x2
#define PERM_ENTER        0x4
#define PERM_SPEAK        0x8
#define PERM_MOVE         0x20
#define PERM_MAKECHANNEL  0x40
#define PERM_WHISPER      0x100
#define PERM_TEXTMESSAGE  0x200
#define PERM_KICK         0x10000
#define PERM_EVERYONE     (PERM_TRAVERSE | PERM_ENTER | PERM_SPEAK | PERM_WHISPER | PERM_TEXTMESSAGE)

// Reject.type and PermissionDenied.type values.
enum { REJECT_INVALID_USERNAME = 2, REJECT_USERNAME_IN_USE = 5, REJECT_SERVER_FULL = 6 };
enum { DENY_TEXT = 0, DENY_PERMISSION = 1, DENY_TEXT_TOO_LONG = 4, DENY_USER_NAME = 8 };

size_t msg_version(uint8_t *b, size_t cap, uint32_t version, const char *release, const char *os, const char *os_version);
size_t msg_cryptsetup(uint8_t *b, size_t cap, const uint8_t *key, const uint8_t *client_nonce, const uint8_t *server_nonce);
size_t msg_codecversion(uint8_t *b, size_t cap);
size_t msg_channelstate(uint8_t *b, size_t cap, uint32_t id, bool has_parent, uint32_t parent, const char *name, int32_t position);
size_t msg_channelremove(uint8_t *b, size_t cap, uint32_t id);

typedef struct {
    uint32_t session;
    bool has_actor;     uint32_t actor;
    const char *name;                       // NULL: absent
    bool has_channel;   uint32_t channel;
    bool has_self_mute; bool self_mute;
    bool has_self_deaf; bool self_deaf;
} msg_userstate_t;
size_t msg_userstate(uint8_t *b, size_t cap, const msg_userstate_t *m);

size_t msg_serversync(uint8_t *b, size_t cap, uint32_t session, uint32_t max_bandwidth, const char *welcome, uint64_t permissions);
size_t msg_serverconfig(uint8_t *b, size_t cap, uint32_t max_bandwidth, uint32_t message_length, uint32_t max_users);
size_t msg_ping(uint8_t *b, size_t cap, uint64_t timestamp, uint32_t good, uint32_t late, uint32_t lost, uint32_t resync);
size_t msg_reject(uint8_t *b, size_t cap, uint32_t type, const char *reason);
size_t msg_userremove(uint8_t *b, size_t cap, uint32_t session, const char *reason);
size_t msg_permissiondenied(uint8_t *b, size_t cap, uint32_t type, uint32_t permission, uint32_t channel,
                            uint32_t session, const char *reason);
size_t msg_permissionquery(uint8_t *b, size_t cap, uint32_t channel, uint32_t permissions);

// ---- decoders: false on malformed input ----
typedef struct {
    char username[SRV_NAME_MAX]; bool name_too_long; bool opus;
    char password[SRV_PASSWORD_MAX]; bool password_too_long;
    uint32_t token_hash[SRV_USER_TOKENS]; int n_tokens;   // the access tokens, as msg_token_hash; more are dropped
} msg_auth_t;
// An access token as the core keeps it: 32-bit FNV-1a, so a user's tokens cost 64
// bytes, not 512 (the XIAO holds 44 users in internal RAM). A false match needs
// a guess that collides, which is no easier than guessing the token.
uint32_t msg_token_hash(const uint8_t *p, size_t n);
typedef struct { bool has_session; uint32_t session; bool has_channel; uint32_t channel;
                 bool has_self_mute; bool self_mute; bool has_self_deaf; bool self_deaf; } msg_userstate_in_t;
typedef struct { bool has_client_nonce; uint8_t client_nonce[16]; } msg_cryptsetup_in_t;

bool msg_decode_version(const uint8_t *p, size_t n, uint32_t *version);
bool msg_decode_authenticate(const uint8_t *p, size_t n, msg_auth_t *m);
bool msg_decode_ping(const uint8_t *p, size_t n, uint64_t *timestamp);
bool msg_decode_userstate(const uint8_t *p, size_t n, msg_userstate_in_t *m);
bool msg_decode_cryptsetup(const uint8_t *p, size_t n, msg_cryptsetup_in_t *m);
bool msg_decode_permissionquery(const uint8_t *p, size_t n, uint32_t *channel);
