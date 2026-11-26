#pragma once

// The station's side of the Mumble client: owns the client, maps its events
// onto station_core, and implements the core's server_* ops. Platform-free -
// the transports are injected - so the same code runs on the device and in
// the host harness (host/station_cli.c) against a real server.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "contracts/audio_frame.h"
#include "contracts/station_msg.h"
#include "mumble/mumble.h"
#include "station/station_core.h"
#include "station/station_discover.h"

typedef struct {
    void *ctx;
    void (*voice_rx)(void *ctx, const audio_packet_t *pkt);   // an encoded packet from another talker
    uint32_t (*now_ms)(void);
    mumble_log_fn log;                                        // may be NULL
    int log_level;
    void *(*alloc)(size_t);                                   // zeroed memory for the bridge itself; NULL = calloc (device: PSRAM)
    // Finds the server when no address is configured (station_discover); NULL: never.
    bool (*discover)(const char *pin_hex, station_found_t *out);
} station_bridge_io_t;

typedef struct station_bridge station_bridge_t;

station_bridge_t *station_bridge_create(station_core_t *core, const mumble_transport_t *tr,
                                        const mumble_udp_t *udp, const station_bridge_io_t *io);
void station_bridge_destroy(station_bridge_t *b);
// The core copies its ops at creation, so the bridge is created first (core NULL) and told later.
void station_bridge_set_core(station_bridge_t *b, station_core_t *core);

// These four plug straight into station_ops_t (ctx = the bridge).
void station_bridge_server_connect(void *ctx, const station_config_t *cfg);
void station_bridge_server_disconnect(void *ctx);
void station_bridge_server_join(void *ctx, const char *channel);
void station_bridge_resolve_channels(void *ctx, const station_config_t *cfg);

// Drive the client. Returns true while a connection is being serviced.
bool station_bridge_poll(station_bridge_t *b, uint32_t timeout_ms);
bool station_bridge_connected(const station_bridge_t *b);

// Encoded capture to the server: while the core has the mic open, plus the
// terminator packet the pipeline emits right after it closes.
void station_bridge_send_voice(station_bridge_t *b, const audio_packet_t *pkt);
