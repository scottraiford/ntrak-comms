#pragma once

// The coordinator's logic, with every side effect behind a vtable so it runs
// on the host under test. Owns the session state machine, the PTT gating
// rule, the staged configuration and the published snapshot. One thread.
// No ESP-IDF headers.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "contracts/station_msg.h"

typedef struct {
    void *ctx;
    uint32_t (*now_ms)(void *ctx);
    void (*wifi_connect)(void *ctx, const char *ssid, const char *psk);
    void (*wifi_scan)(void *ctx);
    void (*server_connect)(void *ctx, const station_config_t *cfg);     // TLS, Authenticate; ServerSync -> on_server_connected
    void (*server_disconnect)(void *ctx);
    void (*server_join)(void *ctx, const char *channel);                // confirmation -> on_self_channel
    void (*resolve_channels)(void *ctx, const station_config_t *cfg);   // -> on_channels
    void (*server_tokens)(void *ctx, const char *tokens);              // the access tokens changed (comma-joined); NULL: the next connection carries them
    void (*mic_enable)(void *ctx, bool on);
    void (*set_bitrate)(void *ctx, uint32_t bitrate);                  // the encoder's bitrate, after the server's limit
    void (*config_save)(void *ctx, const station_config_t *cfg);
    void (*publish)(void *ctx, const station_evt_t *ev, const station_snapshot_t *snap);
    void *(*alloc)(size_t);                                            // zeroed memory for the core itself; NULL = calloc (device: PSRAM)
    // Optional (NULL = not supported on this platform).
    void (*update_mode)(void *ctx, bool on);                           // persist the flag, then restart (the device reboots)
    void (*ota_serve)(void *ctx);                                      // update mode, WiFi up: start serving the OTA page; idempotent
    void (*app_healthy)(void *ctx);                                    // first ServerSync of this boot: the image may cancel rollback
    void (*set_volume)(void *ctx, uint8_t volume);                     // the earpiece, live; called with the boot volume at create
    // Servers on the network (station_discover): blocking, ~1.5 s; with pin_hex it may return as
    // soon as that server answers. Returns how many were written to out.
    int  (*server_discover)(void *ctx, const char *pin_hex, station_server_t *out, int max);
} station_ops_t;

typedef struct station_core station_core_t;

#define STATION_JOIN_TIMEOUT_MS  5000
#define STATION_BACKOFF_MIN_MS   1000
#define STATION_BACKOFF_MAX_MS  30000
// Mumble's max_bandwidth counts packet overhead: IP 20 + UDP 8 + OCB2 4 + type 1 +
// sequence 2 + length 2 = 37 bytes, 49 over the TCP tunnel, at 50 packets/s.
#define STATION_PACKET_OVERHEAD_BPS (49 * 8 * 50)
#define STATION_BITRATE_MIN  6000

// Starts the boot flow immediately: WiFi association begins during the
// splash (docs/ui.md §2). `cfg` is the configuration loaded from NVS.
station_core_t *station_core_create(const station_ops_t *ops, const station_config_t *cfg);
void            station_core_destroy(station_core_t *s);

// Update mode (docs/architecture.md, OTA): once WiFi is up the core goes to
// STATION_STATE_UPDATE with the page's URL as the reason and calls ota_serve,
// instead of connecting to the server. Call right after create, before WiFi is up.
// `port` is where the platform serves the page; 80 is left out of the address.
void            station_core_set_update_mode(station_core_t *s, bool on, uint16_t port);

void station_core_command(station_core_t *s, const station_cmd_t *cmd);
void station_core_tick(station_core_t *s);          // backoff and join timeouts

// Platform -> core.
void station_core_on_wifi_up(station_core_t *s, const char *ip);
void station_core_on_wifi_down(station_core_t *s, bool failed_to_associate, const char *reason);   // reason may be NULL
void station_core_on_scan(station_core_t *s, const station_scan_entry_t *e, int n);
void station_core_on_server_connected(station_core_t *s);
void station_core_on_server_bandwidth(station_core_t *s, uint32_t max_bandwidth);   // from ServerSync; 0 = no limit
void station_core_on_server_lost(station_core_t *s, int error, const char *reason);                 // reason may be NULL
void station_core_on_channels(station_core_t *s, const bool available[STATION_BUTTONS]);
void station_core_on_channel_list(station_core_t *s, const station_channel_t *ch, int n);   // the server's channels, live
void station_core_on_self_channel(station_core_t *s, const char *path);      // the channel's path; NULL = unknown
void station_core_on_join_denied(station_core_t *s);
void station_core_on_talker(station_core_t *s, const char *name);           // NULL = nobody

// The platform calls this periodically so the UI's memory figures stay fresh.
void station_core_publish_status(station_core_t *s);

const station_snapshot_t *station_core_snapshot(const station_core_t *s);
bool                      station_core_mic_open(const station_core_t *s);
