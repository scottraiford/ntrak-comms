#pragma once

// Control-plane types. Commands travel toward `station`; events travel out
// from it. Nothing here allocates and nothing here blocks.

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    STATION_STATE_BOOT = 0,
    STATION_STATE_WIFI_CONNECTING,
    STATION_STATE_TLS_HANDSHAKE,
    STATION_STATE_AUTHENTICATING,
    STATION_STATE_SYNCING,
    STATION_STATE_READY,          // the only state in which the mic may be live
    STATION_STATE_BACKOFF,
} station_state_t;

// From `ui`. Button indices are 0..3 (docs/ui.md §4).
typedef enum {
    STATION_CMD_BUTTON_DOWN = 0,   // arg = button; join if not joined, else PTT start
    STATION_CMD_BUTTON_UP,         // arg = button; PTT stop
    STATION_CMD_GROW_DONE,         // arg = button; the join animation finished
    STATION_CMD_SET_VOLUME,
    STATION_CMD_SAVE_CONFIG,
    STATION_CMD_RECONNECT,
} station_cmd_kind_t;

typedef struct {
    station_cmd_kind_t kind;
    int32_t            arg;
} station_cmd_t;

// To `ui`. The mic opens only on JOINED (server confirmed), never on GROW_DONE
// alone - audio sent before the confirmation lands in the previous channel.
typedef enum {
    STATION_EVT_STATE_CHANGED = 0,
    STATION_EVT_JOINING,           // arg = button; ui starts the grow animation
    STATION_EVT_JOINED,            // arg = button; server confirmed
    STATION_EVT_JOIN_DENIED,       // arg = button; ui shrinks it back, shows error
    STATION_EVT_TRANSMITTING,      // arg = 1 mic open, 0 closed
    STATION_EVT_TALKER_CHANGED,
    STATION_EVT_ERROR,
} station_evt_kind_t;

typedef struct {
    station_evt_kind_t kind;
    station_state_t    state;
    int32_t            arg;
} station_evt_t;

// What `ui` renders. Published by `station`; never read from `mumble`'s live
// server model, which is mutated on the network task.
#define STATION_BUTTONS 4

typedef struct {
    char    label[16];
    char    channel[32];
    uint8_t color;                 // palette index, docs/ui.md §7
    bool    available;             // channel exists on the server
} station_button_t;

typedef struct {
    station_state_t  state;
    station_button_t buttons[STATION_BUTTONS];
    int8_t           joined;       // button index, or -1
    bool             transmitting;
    char             talker_name[32];
    char             station_name[32];
    char             ip[16];
    uint8_t          volume;
    bool             headset_present;
} station_snapshot_t;
