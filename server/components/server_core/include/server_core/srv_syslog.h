#pragma once

// Syslog lines for the server's events, in the stations' format: RFC 5424
// framing, the message a run of key="value" pairs. Platform-free: the device
// formats here and only adds the UDP socket. One line per call.
//
//   <134>1 2026-11-25T23:05:33Z ntrak-server ntrak-server - join - user="Demo 1" session=3 channel="Lobby"
//
// Facility is local0. The timestamp is "-" until the clock has been set.

#include <stddef.h>
#include <time.h>
#include "server_core/server.h"

enum { SRV_LOG_ERR = 3, SRV_LOG_WARNING = 4, SRV_LOG_NOTICE = 5, SRV_LOG_INFO = 6 };

// Append key="value" (or key=value for numbers) to a message under construction;
// return the new length. Quotes and backslashes in values are escaped.
size_t srv_syslog_kv(char *msg, size_t cap, size_t len, const char *key, const char *value);
size_t srv_syslog_kvn(char *msg, size_t cap, size_t len, const char *key, long value);

// A whole line. `host` is made syslog-safe (spaces to '-', printable ASCII, "-"
// when empty); `now` before 2020 means the clock is not set.
size_t srv_syslog_line(char *out, size_t cap, int severity, const char *host, const char *app,
                       time_t now, const char *msgid, const char *msg);

// A core event as a line: join, leave, move, talk (start) and quiet (stop).
size_t srv_syslog_event(char *out, size_t cap, const srv_event_t *ev, const char *host, time_t now);
