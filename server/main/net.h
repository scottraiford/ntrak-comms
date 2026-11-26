#pragma once

#include <stdbool.h>
#include "esp_err.h"

// WiFi as a station, from the credentials in NVS (namespace "wifi", keys
// "ssid" and "psk", written by `make server-flash-config`). Power save is off:
// every voice packet crosses the air twice, and modem sleep adds 100 ms+ of
// jitter. Reconnects forever.
esp_err_t net_start(void);
bool net_up(void);
const char *net_ip(void);      // "" until DHCP has answered
