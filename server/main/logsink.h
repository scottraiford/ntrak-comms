#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "server_config/server_config.h"
#include "server_core/server.h"
#include "server_core/srv_logring.h"

// Time, syslog and the page's log (docs/server.md, "Milestone 4" and "The log").
//
// Time: the POSIX time zone from the configuration, SNTP with DHCP's server
// (option 42) first and the configured one as fallback, smooth after the first
// set.
//
// The log: every line the server writes - and, with "Accept syslog from
// stations", every line a station sends to UDP 514 - goes into a ring of the
// last SRV_LOG_ENTRIES that the page shows. With a syslog host configured the
// same lines are forwarded there. Lines are formatted where the event happens -
// often inside the core's lock, on the control or voice task - and queued; a
// low-priority task resolves the host and sends, so a slow DNS server never
// holds up voice. One UDP socket receives and sends.
#define LOGSINK_HOST "ntrak-server"
#define LOGSINK_PORT 514

void logsink_start(const server_config_t *c);
void logsink_net_up(void);                       // first time: SNTP starts
void logsink_event(const srv_event_t *ev);       // the core's events
void logsink_line(int severity, const char *msgid, const char *msg);
bool logsink_clock(char *buf, size_t cap);       // local time, or false while unset
bool logsink_time_synced(void);                  // true once, after the first SNTP set

// The ring, for the page: [first, next) are held.
void logsink_log_range(uint32_t *first, uint32_t *next);
bool logsink_log_get(uint32_t seq, srv_log_entry_t *out);
