#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "board.h"
#include "server_config/server_config.h"

// The network, whatever the board has: WiFi (net_wifi.c) or Ethernet
// (net_eth.c), and mDNS on either (net_mdns.c).
#define NET_HOSTNAME     "ntrak-server"

esp_err_t net_start(const server_config_t *c);
bool net_up(void);
const char *net_ip(void);          // "" until DHCP has answered
const char *net_kind(void);        // "WiFi" or "Ethernet", for messages
void net_tick(uint32_t uptime_ms); // once a second

// mDNS: NET_HOSTNAME.local, the Mumble service (_mumble._tcp, which desktop Mumble
// lists under LAN servers) named `name`, and the page (_http._tcp).
esp_err_t net_advertise(const char *name, uint16_t mumble_port);

#if BOARD_WIFI
// WiFi as a station on the configured network, power save off (every voice
// packet crosses the air twice; modem sleep adds 100 ms+ of jitter), retrying
// forever. With no network configured, or no address within NET_AP_AFTER_MS,
// the server also opens its own: ntrak-server-XXXX (open, the last two bytes of
// the MAC), with the page at 192.168.4.1, until the network is joined.
#define NET_AP_AFTER_MS  (2 * 60 * 1000)

// Antenna (docs/server.md, "The antenna"): automatic measures the network on both
// antennas before joining - at start-up and whenever WiFi is lost - and uses the
// external one only if it is at least NET_ANT_MARGIN_DB stronger.
enum { NET_ANT_AUTO = 0, NET_ANT_BUILTIN = 1, NET_ANT_EXTERNAL = 2 };
#define NET_ANT_MARGIN_DB  4
#define NET_RSSI_NONE   (-127)     // a survey heard nothing on that antenna

bool net_ap_active(void);
const char *net_ap_ssid(void);
// Open the setup network for `seconds` even with WiFi up (the button's very long hold).
#define NET_AP_FORCE_S (15 * 60)
void net_ap_force(uint32_t seconds);

typedef struct {
    uint8_t mode;                  // NET_ANT_*
    bool    external;              // in use now
    int8_t  rssi;                  // the network now (0 while not joined)
    bool    surveyed;
    int8_t  survey_builtin, survey_external;   // the last survey, NET_RSSI_NONE if not heard
} net_antenna_t;
void net_antenna(net_antenna_t *out);

typedef struct { char ssid[33]; int8_t rssi; bool secure; } net_ap_t;
int net_scan(net_ap_t *out, int cap);   // blocking, ~2 s; -1 on failure
#endif

#if BOARD_ETHERNET
typedef struct { bool link; int mbps; bool full_duplex; } net_eth_t;
void net_eth(net_eth_t *out);
#endif
