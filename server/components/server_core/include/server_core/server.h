#pragma once

// The Mumble server's core: users, channels, the control protocol and voice
// routing. Platform-free (docs/server.md): it never sees a socket or TLS. The
// glue owns both and talks to it in plaintext:
//
//   srv_conn_open    a TLS handshake completed; the core sends Version
//   srv_conn_data    decrypted bytes from that connection (any chunking)
//   srv_conn_closed  the connection is gone, for whatever reason
//   srv_udp          a datagram on the voice port (voice, Mumble's list ping, or a
//                    station's discovery probe: mumble_wire/discovery.h)
//   srv_tick         about once a second: timeouts
//
// and the core answers through srv_ops_t. ops.tcp_close only *asks*: the glue
// closes the connection and then calls srv_conn_closed, never from inside an
// ops callback. Not thread-safe: one caller at a time (the device glue holds a
// mutex, so voice can be handled on its own task).
//
// Channels are a two-level tree: the root (id 0), Lobby (id 1, under the root)
// and up to SRV_SUBCHANNELS_MAX channels under Lobby, each at a fixed id: cfg.sub[i]
// is id 2 + i, so adding or removing one never renumbers another. Stations name
// them by path, "Lobby/Red". Users arrive in Lobby. With lobby_hears_all, voice in
// a channel under Lobby also reaches Lobby's users. The page edits the tree while
// running (srv_channel_add/_rename/_remove) and every client is told.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SRV_NAME_MAX         32       // a user or channel name, with its NUL
#define SRV_WELCOME_MAX     128
#define SRV_SUBCHANNELS_MAX   8
#define SRV_CHANNELS_MAX     (2 + SRV_SUBCHANNELS_MAX)
#define SRV_MSG_MAX        2048       // a larger control message is skipped unread
#define SRV_TEXT_MAX        512       // ServerConfig.message_length
#define SRV_TIMEOUT_MS    30000       // nothing from a client in this long: dropped
#define SRV_VERSION   0x00010400u     // 1.4.0: keeps 1.5 clients on legacy voice framing
#define SRV_TOKEN_MAX        32       // an access token, with its NUL
#define SRV_PASSWORD_MAX     64       // the admin password, with its NUL
#define SRV_USER_TOKENS      16       // the access tokens kept per user, as many as a station keeps; more are ignored

typedef struct {
    uint32_t ip;                      // IPv4, host byte order
    uint16_t port;
} srv_addr_t;

typedef enum {
    SRV_EVT_JOIN,                     // authenticated: name, channel
    SRV_EVT_LEAVE,                    // name, reason
    SRV_EVT_MOVE,                     // name, channel (the new one)
    SRV_EVT_TALK_START,               // name, channel
    SRV_EVT_TALK_STOP,
} srv_evt_kind_t;

typedef struct {
    srv_evt_kind_t kind;
    uint32_t       session;
    const char    *name;
    const char    *channel;           // its path, "Lobby/Red"
    const char    *reason;            // LEAVE only
    bool           admin;             // the user presented the admin password
} srv_event_t;

typedef struct {
    void *ctx;
    // 0 once every byte is queued or written; <0 if the connection is broken
    // (the core then asks for it to be closed).
    int      (*tcp_send)(void *ctx, int conn, const void *buf, size_t len);
    void     (*tcp_close)(void *ctx, int conn);
    int      (*udp_send)(void *ctx, const srv_addr_t *to, const void *buf, size_t len);
    uint32_t (*now_ms)(void *ctx);
    void     (*random)(void *ctx, void *buf, size_t len);
    void     (*log)(void *ctx, int level, const char *msg);     // 0 error .. 3 debug; may be NULL
    void     (*event)(void *ctx, const srv_event_t *ev);        // may be NULL
    // Voice heard in the monitored channels (srv_set_monitor), decrypted: the
    // talker's session, its sequence (10 ms units), one Opus frame and whether it
    // ends the transmission. Once per frame however many monitored channels hear
    // it. Called from inside srv_udp or srv_conn_data, so under the caller's lock:
    // it must not block. May be NULL.
    void     (*monitor)(void *ctx, uint32_t session, int64_t sequence, const uint8_t *opus, size_t len, bool last);
} srv_ops_t;

typedef struct {
    char     root[SRV_NAME_MAX];      // the root's name; stations' paths do not include it
    char     lobby[SRV_NAME_MAX];
    char     sub[SRV_SUBCHANNELS_MAX][SRV_NAME_MAX];   // empty entries are skipped
    char     sub_token[SRV_SUBCHANNELS_MAX][SRV_TOKEN_MAX];   // each one's access token; empty: open to all
    bool     lobby_hears_all;
    uint16_t max_users;               // authenticated users; at least 1
    uint32_t max_bandwidth;           // bits/s per client, announced in ServerSync
    char     welcome[SRV_WELCOME_MAX];
    char     admin_password[SRV_PASSWORD_MAX];   // a client presenting it is admin (srv_set_admin_password); empty: none
    const char *os, *os_version;      // announced in Version
    int      log_level;               // highest level passed to ops.log
    uint16_t port;                    // the Mumble port, for discovery replies
    uint8_t  cert_sha256[32];         // the certificate's SHA-256, for discovery replies
} srv_cfg_t;

void srv_cfg_defaults(srv_cfg_t *cfg);   // Root > Lobby > Red, Blue, Green, Purple; 50 users

typedef struct srv srv_t;

srv_t *srv_create(const srv_cfg_t *cfg, const srv_ops_t *ops);
void   srv_destroy(srv_t *s);

// `conn` is the glue's handle, any int it can look up again. False: no room
// (the glue closes it at once and must not call srv_conn_closed).
bool srv_conn_open(srv_t *s, int conn, const srv_addr_t *peer);
void srv_conn_data(srv_t *s, int conn, const uint8_t *data, size_t len);
void srv_conn_closed(srv_t *s, int conn);
void srv_udp(srv_t *s, const srv_addr_t *from, const uint8_t *data, size_t len);
void srv_tick(srv_t *s);

// For the status page.
typedef struct {
    uint32_t session;
    char     name[SRV_NAME_MAX];
    char     channel[2 * SRV_NAME_MAX];
    bool     udp, talking, self_mute, self_deaf, admin;
    uint32_t idle_ms;
    uint32_t udp_good, udp_late, udp_lost;
    srv_addr_t addr;                  // where its control connection comes from
} srv_user_info_t;

int  srv_user_count(const srv_t *s);                                  // authenticated
int  srv_talking(const srv_t *s);                                     // users transmitting now
int  srv_users(const srv_t *s, srv_user_info_t *out, int cap);        // fills, returns the count
int  srv_channel_count(const srv_t *s);                                // channels in use
// False for an id that is not a channel now; ids run 0 .. SRV_CHANNELS_MAX - 1.
bool srv_channel_path(const srv_t *s, uint32_t id, char *buf, size_t cap);

// Editing the tree while running, as the page does. Names follow the same rules
// as the configuration (server_config_check): present, shorter than
// SRV_NAME_MAX, no '/', and under Lobby unique and not Lobby's name; the root's
// may repeat one. Each returns NULL once every client has been told
// (ChannelState, or ChannelRemove after moving the channel's users to Lobby,
// which they hear as a move), else why not. The caller saves the result.
const char *srv_channel_add(srv_t *s, const char *name, uint32_t *id);     // under Lobby, the first free id
const char *srv_channel_rename(srv_t *s, uint32_t id, const char *name);   // the root, Lobby or a channel
const char *srv_channel_remove(srv_t *s, uint32_t id);                     // a channel under Lobby

// Access tokens (Mumble's access tokens). A channel under Lobby may have one; a
// user may then enter it, and hear it from Lobby with lobby_hears_all, only if
// the code is among the tokens its Authenticate carried (a later Authenticate
// replaces them, as Mumble clients send when their list changes). Matched
// exactly, case and all. Setting a code moves the channel's users who lack it to
// Lobby. A code is shorter than SRV_TOKEN_MAX and has no ',' (stations list theirs
// separated by commas); empty opens the channel. The monitor (ops.monitor) is the
// server's own and hears every channel.
const char *srv_channel_set_token(srv_t *s, uint32_t id, const char *token);
const char *srv_channel_token(const srv_t *s, uint32_t id);                // "" when open or not a channel

// The monitored channels, a bit per channel id (bit 0 the root): what a user in
// any of them would hear (lobby_hears_all included) also goes to ops.monitor.
// Bits for ids that are not channels are dropped. None at create.
void     srv_set_monitor(srv_t *s, uint32_t channels);
uint32_t srv_monitor(const srv_t *s);

// Broadcast: voice spoken in a monitored channel (by someone in it, not heard
// there through lobby_hears_all) also goes to every user in every channel, as
// an announcement - access tokens included, since it is pushed out, not
// entered. Off at start; the monitor's channels and this together are the PA.
void srv_set_broadcast(srv_t *s, bool on);

// The admin password: a client whose Authenticate carries it (Mumble's server
// password field), whatever its user name, is marked admin. The mark grants
// nothing yet; srv_users and the join event report it. A wrong or missing
// password still joins, without the mark. Changing the password takes the mark
// from everyone: they get it again by reconnecting with the new one.
void srv_set_admin_password(srv_t *s, const char *password);
bool srv_broadcast(const srv_t *s);
