#pragma once

// Finding the server on the LAN (docs/server.md, "Discovery"): a probe
// broadcast to UDP 64738, three times over STATION_DISCOVER_MS, and the first
// valid reply taken. With `pin_hex` (a station's cert_fp) only a server whose
// certificate matches is accepted. Plain BSD sockets: lwIP on the device, the
// host's own on the Mac, the same source. Blocking; call it where a connect
// would block anyway (the bridge's server_connect).

#include <stdbool.h>
#include <stdint.h>

#define STATION_DISCOVER_MS 1500

typedef struct {
    char     host[16];        // dotted IPv4, from the reply's source address
    uint16_t port;
    char     name[32];
    uint16_t users, max_users;
} station_found_t;

bool station_discover(const char *pin_hex, station_found_t *out);
