#pragma once

// Mumble client: TLS control channel, voice over the TCP tunnel, server
// model. Returns plain ints, not esp_err_t, and includes no ESP-IDF header,
// so it builds on the host.
//
// Announces protocol 1.2.4 and speaks the legacy voice framing, which every
// server from umurmur through Mumble 1.5 accepts. See docs/protocol.md.
//
// Threading: not thread-safe. One task owns the client and drives it with
// mumble_client_poll(); every callback runs on that task.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "mumble/transport.h"

#define MUMBLE_OK              0
#define MUMBLE_ERR_ARG       (-1)
#define MUMBLE_ERR_IO        (-2)   // transport failed or closed
#define MUMBLE_ERR_CERT      (-3)   // pinned fingerprint mismatch
#define MUMBLE_ERR_REJECTED  (-4)   // server sent Reject
#define MUMBLE_ERR_STATE     (-5)   // call not valid in this state
#define MUMBLE_ERR_NOMEM     (-6)
#define MUMBLE_ERR_TIMEOUT   (-7)   // nothing from the server for liveness_ms
#define MUMBLE_ERR_PROTO     (-8)   // malformed message

#define MUMBLE_NAME_MAX      32
#define MUMBLE_HOST_MAX      64
#define MUMBLE_PASS_MAX      64
#define MUMBLE_TOKENS_MAX    16   // access tokens kept and sent; more are ignored
#define MUMBLE_TOKEN_MAX     32   // one access token with its terminator; longer ones are ignored
#define MUMBLE_WELCOME_MAX  128
#define MUMBLE_VOICE_MAX   1000   // one Opus frame; the wire allows 8191

typedef enum {
    MUMBLE_DISCONNECTED = 0,
    MUMBLE_CONNECTING,        // transport connecting (transient, inside connect())
    MUMBLE_AUTHENTICATING,    // Version + Authenticate sent, waiting for ServerSync
    MUMBLE_READY,
} mumble_state_t;

typedef enum {
    MUMBLE_EVT_STATE = 0,         // state changed; error set on failure
    MUMBLE_EVT_SERVER_SYNC,       // session known, channel/user tables populated
    MUMBLE_EVT_CODEC,             // server's codec choice; opus=false means we cannot talk
    MUMBLE_EVT_CHANNEL,           // channel added or updated (partial updates merged)
    MUMBLE_EVT_CHANNEL_REMOVED,
    MUMBLE_EVT_USER,              // user added or updated
    MUMBLE_EVT_USER_REMOVED,
    MUMBLE_EVT_SELF_CHANNEL,      // own channel known or changed (a join confirmed)
    MUMBLE_EVT_PERMISSION_DENIED,
    MUMBLE_EVT_REJECT,
    MUMBLE_EVT_TEXT,
    MUMBLE_EVT_VOICE,             // one Opus packet from another user
    MUMBLE_EVT_UDP,               // the UDP voice path came up or fell back to the tunnel
} mumble_evt_kind_t;

// Pointers inside an event are valid only during the callback.
typedef struct {
    mumble_evt_kind_t kind;
    union {
        struct { mumble_state_t state; int error; } state;
        struct { uint32_t session; uint32_t max_bandwidth; const char *welcome; } sync;
        struct { bool opus; } codec;
        struct { uint32_t id; uint32_t parent; const char *name; } channel;
        struct { uint32_t id; } channel_removed;
        struct { uint32_t session; uint32_t channel; const char *name; } user;
        struct { uint32_t session; } user_removed;
        struct { uint32_t channel; } self_channel;
        struct { uint32_t type; uint32_t channel; const char *reason; } denied;
        struct { uint32_t type; const char *reason; } reject;
        struct { uint32_t actor; const char *text; } text;
        struct { uint32_t session; int64_t sequence; uint8_t target;
                 const uint8_t *data; size_t len; bool last; bool udp; } voice;
        struct { bool up; } udp;
    };
} mumble_event_t;

typedef void (*mumble_event_fn)(void *user, const mumble_event_t *ev);
// level: 0 error, 1 warning, 2 info, 3 debug. msg is NUL-terminated, no newline.
typedef void (*mumble_log_fn)(void *user, int level, const char *msg);

typedef struct {
    const char *host;
    uint16_t    port;                // 0 -> 64738
    const char *username;
    const char *password;            // NULL or "" for an open server
    const char *const *tokens;       // access tokens (codes for locked channels), sent with Authenticate; may be NULL
    int         n_tokens;
    const char *cert_sha256_hex;     // 64 hex chars to pin, NULL to accept any
    const char *os;                  // announced in Version; NULL -> "unknown"
    const char *os_version;
    uint32_t    ping_interval_ms;    // 0 -> 5000
    uint32_t    liveness_ms;         // 0 -> 30000
    uint32_t  (*now_ms)(void);       // monotonic, required
    mumble_event_fn on_event;
    mumble_log_fn   log;             // NULL to silence
    int             log_level;       // highest level to pass to log
    void           *user;            // handed back to on_event and log
} mumble_config_t;

typedef struct mumble_client mumble_client_t;

// Strings in cfg are copied; cfg need not outlive the call. `udp` may be NULL:
// voice then always uses the tunnel.
int  mumble_client_create(mumble_client_t **out, const mumble_config_t *cfg,
                          const mumble_transport_t *transport, const mumble_udp_t *udp);
void mumble_client_destroy(mumble_client_t *c);

// Connects the transport, checks the pin, sends Version and Authenticate.
// READY arrives later as MUMBLE_EVT_STATE from poll().
int  mumble_client_connect(mumble_client_t *c);
void mumble_client_disconnect(mumble_client_t *c);

// Reads for up to timeout_ms, dispatches every complete message, sends the
// periodic Ping, enforces liveness. Call continuously from one task.
int  mumble_client_poll(mumble_client_t *c, uint32_t timeout_ms);

mumble_state_t mumble_client_state(const mumble_client_t *c);
uint32_t       mumble_client_session(const mumble_client_t *c);
int            mumble_client_channel(const mumble_client_t *c);    // own channel id, -1 unknown
bool           mumble_client_opus(const mumble_client_t *c);
bool           mumble_client_udp(const mumble_client_t *c);        // voice currently goes over UDP
int            mumble_find_channel(const mumble_client_t *c, const char *name);   // id or -1
const char    *mumble_channel_name(const mumble_client_t *c, uint32_t id);        // NULL if unknown
int            mumble_channel_count(const mumble_client_t *c);
const char    *mumble_channel_at(const mumble_client_t *c, int index, uint32_t *id);  // NULL past the end
// Channel paths: names joined by '/' from the root down, the root itself being
// "/". Mumble's reference server forbids '/' in names, so paths are unambiguous.
bool           mumble_channel_path(const mumble_client_t *c, uint32_t id, char *buf, size_t cap);
// Exact path first ("/" is the root); then a bare name anywhere in the tree. -1 if none.
int            mumble_find_channel_path(const mumble_client_t *c, const char *path);
const char    *mumble_user_name(const mumble_client_t *c, uint32_t session);

// Replaces the access tokens. Connected, they go to the server at once in a new Authenticate,
// which servers take as the client's whole list; still signing in, they follow when it is done.
int  mumble_set_tokens(mumble_client_t *c, const char *const *tokens, int n);

// Asks to move; the server confirms with MUMBLE_EVT_SELF_CHANNEL or refuses
// with MUMBLE_EVT_PERMISSION_DENIED. Not in the new channel until confirmed.
int  mumble_join_channel(mumble_client_t *c, uint32_t channel_id);

// One Opus frame, over UDP when that path is up, else the TCP tunnel. `sequence` counts 10 ms units (a 20 ms
// frame advances it by 2); `last` marks the end of a transmission.
int  mumble_send_voice(mumble_client_t *c, const uint8_t *opus, size_t len,
                       int64_t sequence, bool last);
