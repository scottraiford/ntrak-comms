#pragma once

// Syslog lines for the station's events: RFC 5424 framing, the message a run of
// key="value" pairs. Platform-free - the device and the Mac app both format
// here and only differ in the UDP socket. One line per call, nothing retained.
//
//   <134>1 2026-10-26T14:05:33Z Yard-tower ntrak-comms - join - event="joined" button=2 channel="Lobby/Red"
//
// Facility is local0. The timestamp is "-" until the clock has been set.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include "contracts/station_msg.h"

enum { SYSLOG_ERR = 3, SYSLOG_WARNING = 4, SYSLOG_NOTICE = 5, SYSLOG_INFO = 6 };

typedef struct {
    const char *app;        // APP-NAME; "ntrak-comms"
    time_t      now;        // 0 or anything before 2020 = clock not set
} station_syslog_ctx_t;

// Appends key="value" (or key=value for numbers) to a message under construction;
// returns the new length. Quotes and backslashes in values are escaped.
size_t station_syslog_kv(char *msg, size_t cap, size_t len, const char *key, const char *value);
size_t station_syslog_kvn(char *msg, size_t cap, size_t len, const char *key, long value);

// A whole line from a ready message. The hostname is the station's name made
// syslog-safe (spaces to '-', ASCII only; "-" when empty).
size_t station_syslog_line(char *out, size_t cap, const station_snapshot_t *snap, const station_syslog_ctx_t *ctx,
                           int severity, const char *msgid, const char *msg);

// Where lines go now: the Syslog host and port, or the server's address (snapshot.server_addr)
// and port 514, per cfg->syslog_to. False when they go nowhere: off, no host set, or the
// server not yet known (lines before the first connection attempt are dropped).
bool station_syslog_dest(const station_config_t *cfg, const char *server_addr, char *host, size_t cap, uint16_t *port);

// A station event as a line; 0 when the event is not worth a line (status ticks, scans, list refreshes).
size_t station_syslog_event(char *out, size_t cap, const station_evt_t *ev, const station_snapshot_t *snap,
                            const station_syslog_ctx_t *ctx);

// A configuration save as a line naming every changed field with its new value
// (the WiFi password as "***"); 0 when nothing changed.
size_t station_syslog_config(char *out, size_t cap, const station_config_t *old, const station_config_t *new,
                             const station_snapshot_t *snap, const station_syslog_ctx_t *ctx);
