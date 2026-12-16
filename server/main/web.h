#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "board.h"
#include "server_config/server_config.h"
#include "tls_identity.h"

// The always-on web server, port 80, no password (docs/server.md):
//
//   GET  /                the page (web/index.html), built from /api/schema
//   GET  /api/schema      the configuration table
//   GET  /api/config      the saved configuration (the WiFi password is never sent)
//   POST /api/config      JSON keyed by schema key; validated, saved; applies on restart
//   GET  /api/state       firmware, network, memory, certificate, last scan
//   POST /api/scan        scan for WiFi networks, then /api/state (WiFi boards)
//   GET  /api/status      users on the server now, the channels, the network
//                         (antenna or Ethernet link) and Tailscale
//   GET  /api/heap        memory and connection counters (make server-load)
//   GET  /api/log?after=N the event log: the server's lines and stations' syslog
//   POST /api/restart     restart (applies saved changes)
//   POST /ota             a firmware image into the inactive slot, then restart - only
//                         while upload is open (web_ota_open)
//
// `running` is the configuration the server started with; saved changes are
// compared with it to tell the page a restart is needed.
esp_err_t web_start(const tls_identity_t *id, const server_config_t *running, uint16_t max_users_limit);

// Firmware upload (POST /ota) is refused unless opened, and a successful upload
// closes it. It opens only for someone at the server, for WEB_OTA_OPEN_S: after the
// server is powered on or reset by hand (web_ota_open_at_boot; never after a
// restart from the page, an update or a crash), and on a board with a button when
// the button is held (button.c).
#define WEB_OTA_OPEN_S 600
void web_ota_open(int seconds);
void web_ota_open_at_boot(void);                 // reads why the chip reset; logs either way
int  web_ota_seconds_left(void);                 // 0 when closed
