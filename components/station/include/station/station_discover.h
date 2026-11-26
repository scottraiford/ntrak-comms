#pragma once

// Finding the server on the LAN (docs/server.md, "Discovery"): a probe
// broadcast to UDP 64738, three times over STATION_DISCOVER_MS, and every
// valid reply collected, one entry per server (certificate and address). With
// `pin_hex` (a station's cert_fp) it returns as soon as that server answers,
// with whatever else answered before it; without, it listens the whole window
// so that a second server is not missed. Plain BSD sockets: lwIP on the
// device, the host's own on the Mac, the same source. Blocking; it is the
// core's server_discover op (ctx unused), called where a connect would block anyway.

#include <stdint.h>
#include "contracts/station_msg.h"

#define STATION_DISCOVER_MS 1500

// Returns how many servers were written to `out` (at most `max`); 0 if none answered.
int station_discover(void *ctx, const char *pin_hex, station_server_t *out, int max);
