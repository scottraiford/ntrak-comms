#pragma once

// Control-plane types. Commands travel toward `station`; events travel out
// from it; the snapshot is what `ui` renders. Nothing here allocates and
// nothing here blocks. Host-safe: stdint/stdbool only.

#include <stdbool.h>
#include <stdint.h>

#define STATION_BUTTONS   4
// How a PTT button transmits (docs/ui.md §4): a tap toggles transmission, or it lasts while held.
enum { STATION_PTT_LATCHING = 0, STATION_PTT_MOMENTARY = 1 };
// Where the station's syslog goes: nowhere, the server it connects to, or the Syslog host setting.
enum { STATION_SYSLOG_OFF = 0, STATION_SYSLOG_SERVER = 1, STATION_SYSLOG_ADDRESS = 2 };
#define STATION_SYSLOG_SERVER_PORT 514   // the server listens for stations' syslog only there

#define STATION_VOLUME_BOOT 75      // the Initial volume setting's default
// The mic gate's defaults: off; opens at -40 dBFS (bench: a quiet mic -51, speech -13 to -17),
// 2 ms attack, 300 ms hold, 150 ms release.
#define STATION_GATE_LEVEL_DEFAULT   (-40)
#define STATION_GATE_ATTACK_DEFAULT  2
#define STATION_GATE_HOLD_DEFAULT    300
#define STATION_GATE_RELEASE_DEFAULT 150
// Access tokens: codes a server's locked channels ask for (Mumble's own), sent when connecting
// and again whenever they change. Kept as one comma-joined list, so a code has no comma.
#define STATION_TOKENS_MAX   16     // the server keeps this many per user
#define STATION_TOKEN_LEN    31     // bytes in one code, without its terminator
#define STATION_TOKENS_LIST  (STATION_TOKENS_MAX * (STATION_TOKEN_LEN + 1))   // the joined list with its terminator
#define STATION_STR_MAX  STATION_TOKENS_LIST   // the longest field (the access tokens) plus its terminator
#define STATION_SCAN_MAX 12
#define STATION_CHANNELS_MAX 16
#define STATION_SERVERS_MAX 6       // servers kept from one discovery (docs/server.md, "Discovery")

// ---------------------------------------------------------------- state

typedef enum {
    STATION_STATE_BOOT = 0,
    STATION_STATE_UNCONFIGURED,      // no WiFi SSID in NVS, or no server address and several servers found
    STATION_STATE_WIFI_CONNECTING,
    STATION_STATE_WIFI_FAILED,       // association failed
    STATION_STATE_CONNECTING,        // TLS, Authenticate, ServerSync
    STATION_STATE_READY,             // the only state in which the mic may be live
    STATION_STATE_BACKOFF,           // lost the server or WiFi; retrying
    STATION_STATE_UPDATE,            // update mode: WiFi and the OTA page only; audio and Mumble never started
} station_state_t;

// ---------------------------------------------------------------- config (NVS, docs/ui.md §6)

typedef struct {
    char    label[16];
    char    channel[64];             // Mumble channel path: "Lobby/Red"; "/" is the root; a bare name matches anywhere
    uint8_t color;                   // palette index, docs/ui.md §7
} station_button_cfg_t;

typedef struct {
    char     wifi_ssid[33];
    char     wifi_psk[64];
    char     name[32];               // station name = Mumble username
    char     host[64];
    uint16_t port;
    char     cert_fp[65];            // SHA-256 hex, empty = accept any
    char     access_tokens[STATION_TOKENS_LIST];   // "code1,code2": station_tokens_* in station_config.h
    station_button_cfg_t buttons[STATION_BUTTONS];
    uint32_t bitrate;
    uint8_t  initial_volume;         // 0..100, the earpiece volume at boot; the PTT drag changes it live, unsaved
    int8_t   sidetone_db;
    uint8_t  ptt_mode;               // STATION_PTT_LATCHING (0, the default) or STATION_PTT_MOMENTARY
    uint8_t  echo_cancel;            // 1 (the default): the echo canceller runs; 0: ducking alone
    char     ntp_server[64];         // SNTP fallback when DHCP offers none
    char     timezone[48];           // POSIX TZ string for the clock
    uint8_t  syslog_to;              // STATION_SYSLOG_*
    char     syslog_host[64];        // the destination for STATION_SYSLOG_ADDRESS; empty = no logging
    uint16_t syslog_port;
    uint8_t  led_brightness;         // the Module Audio's lights while transmitting, 0..100 %; 0 = off
    uint8_t  gate;                   // the mic gate on what is transmitted: 0 off, 1 on
    int8_t   gate_level_dbfs;        // it opens at this RMS level, -70..-20 dBFS
    uint16_t gate_attack_ms, gate_hold_ms, gate_release_ms;
} station_config_t;

typedef enum {
    STATION_FIELD_WIFI_SSID = 0, STATION_FIELD_WIFI_PSK,
    STATION_FIELD_NAME, STATION_FIELD_HOST, STATION_FIELD_PORT, STATION_FIELD_CERT_FP,
    STATION_FIELD_BUTTON_LABEL, STATION_FIELD_BUTTON_CHANNEL, STATION_FIELD_BUTTON_COLOR,
    STATION_FIELD_BITRATE, STATION_FIELD_INITIAL_VOLUME, STATION_FIELD_SIDETONE, STATION_FIELD_PTT_MODE, STATION_FIELD_ECHO_CANCEL,
    STATION_FIELD_NTP_SERVER, STATION_FIELD_TIMEZONE, STATION_FIELD_SYSLOG_TO, STATION_FIELD_SYSLOG_HOST, STATION_FIELD_SYSLOG_PORT, STATION_FIELD_LED_BRIGHTNESS,
    STATION_FIELD_GATE, STATION_FIELD_GATE_LEVEL, STATION_FIELD_GATE_ATTACK, STATION_FIELD_GATE_HOLD, STATION_FIELD_GATE_RELEASE,
    STATION_FIELD_ACCESS_TOKENS,
    STATION_FIELD_COUNT,             // one past the last field; the schema covers 0..COUNT-1
} station_field_t;

// ---------------------------------------------------------------- commands (ui -> station)

typedef enum {
    STATION_CMD_BUTTON_DOWN = 0,     // index = button; join if not joined, else PTT start
    STATION_CMD_BUTTON_UP,           // index = button; PTT stop
    STATION_CMD_GROW_DONE,           // index = button; the join animation finished
    STATION_CMD_SPLASH_DONE,         // the 5 s splash elapsed; station decides what is next
    STATION_CMD_SET_FIELD,           // field (+ index) with str or arg; staged until SAVE
    STATION_CMD_SAVE_CONFIG,         // persist the staged fields and apply them
    STATION_CMD_DISCARD_CONFIG,      // drop staged fields
    STATION_CMD_WIFI_SCAN,
    STATION_CMD_RECONNECT,
    STATION_CMD_UPDATE_MODE,         // arg 1: persist the flag and restart into update mode; 0: clear it and restart
    STATION_CMD_SET_VOLUME,          // arg 0..100: the earpiece volume, live, never saved
    STATION_CMD_SERVER_SCAN,         // look for servers on the network (blocks the station ~1.5 s) -> SERVER_LIST
} station_cmd_kind_t;

typedef struct {
    station_cmd_kind_t kind;
    uint8_t  field;                  // station_field_t
    uint8_t  index;                  // button index for the BUTTON_* fields and commands
    int32_t  arg;
    char     str[STATION_STR_MAX];
} station_cmd_t;

// ---------------------------------------------------------------- events (station -> ui)

// The mic opens only on JOINED (server confirmed) AND after GROW_DONE - never
// on the animation alone. Audio sent before confirmation lands in the
// previous channel.
typedef enum {
    STATION_EVT_STATE_CHANGED = 0,
    STATION_EVT_OPEN_CONFIG,         // boot flow: unconfigured or WiFi failed after the splash
    STATION_EVT_JOINING,             // arg = button; ui starts the grow animation
    STATION_EVT_JOINED,              // arg = button; server confirmed
    STATION_EVT_JOIN_DENIED,         // arg = button; ui shrinks it back, shows error
    STATION_EVT_TRANSMITTING,        // arg = 1 mic open, 0 closed
    STATION_EVT_TALKER_CHANGED,
    STATION_EVT_SCAN_RESULT,         // snapshot.scan refreshed
    STATION_EVT_CONFIG_CHANGED,      // snapshot.config refreshed (loaded or saved)
    STATION_EVT_CHANNEL_LIST,        // snapshot.channels refreshed from the server (live)
    STATION_EVT_STATUS,              // periodic: snapshot.mem_* refreshed; nothing else changed
    STATION_EVT_ERROR,
    STATION_EVT_SERVER_LIST,         // snapshot.servers / server_scanning refreshed
} station_evt_kind_t;

typedef struct {
    station_evt_kind_t kind;
    station_state_t    state;
    int32_t            arg;
} station_evt_t;

// ---------------------------------------------------------------- snapshot (what `ui` renders)

typedef struct {
    char   ssid[33];
    bool   secure;
    int8_t rssi;
} station_scan_entry_t;

typedef struct { char path[64]; } station_channel_t;    // "Lobby/Red"; the root is "/"

// A server that answered a discovery probe.
typedef struct {
    char     host[16];               // dotted IPv4, where the reply came from
    char     name[32];
    char     cert_fp[65];            // its certificate's SHA-256, lowercase hex: what picking it pins
    uint16_t port, users, max_users;
} station_server_t;

typedef struct {
    station_state_t  state;
    station_config_t config;
    bool     button_available[STATION_BUTTONS];   // channel exists on the server
    int8_t   joined;                              // button index, or -1
    bool     transmitting;
    char     talker_name[32];
    bool     wifi_connected;
    char     ip[16];
    bool     headset_present;
    uint8_t  scan_count;
    station_scan_entry_t scan[STATION_SCAN_MAX];
    uint32_t max_bandwidth;                       // the server's limit, bits/s incl. overhead; 0 = unknown
    uint32_t effective_bitrate;                   // what the encoder is actually set to
    uint8_t  channel_count;                       // 0 while not connected
    station_channel_t channels[STATION_CHANNELS_MAX];
    int32_t  last_error;
    char     reason[48];                          // why the last WiFi or server failure happened; empty when fine
    uint32_t mem_internal_free;                   // bytes; 0 = unknown (filled by the platform at publish)
    uint32_t mem_psram_free;
    bool     update_mode;                         // this boot is an update-mode boot (docs/architecture.md, OTA)
    char     version[32];                         // the running firmware's version, stamped by the platform
    char     server_addr[64];                     // the server's address - configured, or found by discovery - from the
                                                  // latest connection attempt; kept after a loss; "" before the first
    uint8_t  volume;                              // live earpiece volume 0..100: config.initial_volume at boot, then the PTT drag
    bool     server_scanning;                     // a SERVER_SCAN is under way
    uint8_t  server_count;                        // what the last discovery found
    station_server_t servers[STATION_SERVERS_MAX];
} station_snapshot_t;
