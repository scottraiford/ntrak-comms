#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

// WiFi as a station on the configured network, power save off (every voice
// packet crosses the air twice; modem sleep adds 100 ms+ of jitter), retrying
// forever. With no network configured, or no address within NET_AP_AFTER_MS,
// the server also opens its own: ntrak-server-XXXX (open, the last two bytes of
// the MAC), with the page at 192.168.4.1, until the network is joined.
#define NET_AP_AFTER_MS  (2 * 60 * 1000)
#define NET_HOSTNAME     "ntrak-server"

esp_err_t net_start(const char *ssid, const char *psk);
bool net_up(void);
const char *net_ip(void);          // "" until DHCP has answered
bool net_ap_active(void);
const char *net_ap_ssid(void);
void net_tick(uint32_t uptime_ms); // once a second: opens or closes the setup network
// Open the setup network for `seconds` even with WiFi up (the button's very long hold).
#define NET_AP_FORCE_S (15 * 60)
void net_ap_force(uint32_t seconds);

// mDNS: NET_HOSTNAME.local, the Mumble service (_mumble._tcp, which desktop Mumble
// lists under LAN servers) named `name`, and the page (_http._tcp).
esp_err_t net_advertise(const char *name, uint16_t mumble_port);

typedef struct { char ssid[33]; int8_t rssi; bool secure; } net_ap_t;
int net_scan(net_ap_t *out, int cap);   // blocking, ~2 s; -1 on failure
