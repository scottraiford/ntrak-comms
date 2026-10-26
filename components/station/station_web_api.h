#pragma once

// The remote-configuration page's JSON API, free of any platform: the device's
// HTTP server and the Mac app's both call this. Everything is expressed in the
// contracts - a snapshot to read, commands to send - so the page is the touch
// UI's equal. Strings returned are malloc'd; the caller frees them.

#include <stdbool.h>
#include <stdint.h>
#include "contracts/station_msg.h"

typedef struct {
    void *ctx;
    void (*snapshot)(void *ctx, station_snapshot_t *out);     // a copy, taken under the platform's lock
    bool (*send)(void *ctx, const station_cmd_t *cmd);        // onto the command queue
    void (*sleep_ms)(int ms);
    const char *version, *built, *partition;                  // what the running image says about itself
} station_web_io_t;

char *station_web_schema_json(void);
char *station_web_config_json(const station_snapshot_t *s);
char *station_web_state_json(const station_snapshot_t *s, const station_web_io_t *io);

// Applies a JSON object keyed by schema key (per-button fields as arrays) as
// SET_FIELD commands followed by SAVE_CONFIG. Returns the number of values sent,
// -1 when the body is not a JSON object, -2 when the queue refused a command.
int station_web_apply_json(const station_web_io_t *io, const char *body);

// Sends WIFI_SCAN and waits up to wait_ms for results to land in the snapshot.
void station_web_scan(const station_web_io_t *io, int wait_ms);
