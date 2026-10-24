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

typedef enum {
    STATION_CMD_CYCLE_CHANNEL = 0,
    STATION_CMD_SET_CHANNEL,
    STATION_CMD_SET_MUTED,
    STATION_CMD_SET_VOLUME,
    STATION_CMD_RECONNECT,
} station_cmd_kind_t;

typedef struct {
    station_cmd_kind_t kind;
    int32_t            arg;
} station_cmd_t;

typedef enum {
    STATION_EVT_STATE_CHANGED = 0,
    STATION_EVT_CHANNEL_CHANGED,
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
typedef struct {
    station_state_t state;
    char            channel_name[32];
    char            talker_name[32];
    uint8_t         volume;
    bool            muted;
    bool            headset_present;
} station_snapshot_t;
