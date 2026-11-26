#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "server_config/server_config.h"
#include "server_core/server.h"

// Time and syslog (docs/server.md, "Milestone 4").
//
// Time: the POSIX time zone from the configuration, SNTP with DHCP's server
// (option 42) first and the configured one as fallback, smooth after the first
// set. Syslog: RFC 5424 over UDP to the configured host, in the stations' format
// (srv_syslog.c). Lines are formatted where the event happens - often inside the
// core's lock, on the control or voice task - and queued; a low-priority task
// resolves the host and sends them, so a slow DNS server never holds up voice.
// No host configured: nothing is formatted or queued.
#define LOGSINK_HOST "ntrak-server"

void logsink_start(const server_config_t *c);
void logsink_net_up(void);                       // first time: SNTP starts
void logsink_event(const srv_event_t *ev);       // the core's events
void logsink_line(int severity, const char *msgid, const char *msg);
bool logsink_clock(char *buf, size_t cap);       // local time, or false while unset
bool logsink_time_synced(void);                  // true once, after the first SNTP set
