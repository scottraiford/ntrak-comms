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
// The log: every line the server writes - its events, every info, warning and
// error line any part of the firmware prints to the console (ESP-IDF, mbedTLS,
// the Tailscale client, the server's own), and, with "Accept syslog from
// stations", every line a station sends to UDP 514 - goes into a ring of the
// last BOARD_LOG_LINES that the page shows. With a syslog host configured the
// same lines are forwarded there. Lines are formatted where the event happens -
// often inside the core's lock, on the control or voice task - and queued; a
// low-priority task resolves the host and sends, so a slow DNS server never
// holds up voice. One UDP socket receives and sends.
#define LOGSINK_HOST "ntrak-server"
#define LOGSINK_PORT 514

// First thing in app_main: the ring, and the console's lines into it. A
// console line becomes a syslog line with the tag as its MSGID and the text as
// its message ("W (1234) tls: ..." -> MSGID tls, severity warning). The core's
// events (tag "event") are not copied: logsink_event logs them in full.
void logsink_init(void);
// Once the network has started: time, and syslog to and from the network.
void logsink_start(const server_config_t *c);
void logsink_net_up(void);                       // first time: SNTP starts
void logsink_event(const srv_event_t *ev);       // the core's events
void logsink_line(int severity, const char *msgid, const char *msg);
bool logsink_clock(char *buf, size_t cap);       // local time, or false while unset
bool logsink_time_synced(void);                  // true once, after the first SNTP set

// The ring, for the page: [first, next) are held, at most logsink_log_lines().
void logsink_log_range(uint32_t *first, uint32_t *next);
uint32_t logsink_log_lines(void);
bool logsink_log_get(uint32_t seq, srv_log_entry_t *out);
