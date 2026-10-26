#pragma once
// The Mumble client's datagram transport on the device: a connected lwIP
// UDP socket to the server. The client encrypts; this only moves bytes.
#include "mumble/transport.h"
mumble_udp_t *station_udp_esp_new(void);
int           station_udp_esp_fd(const mumble_udp_t *m);   // the socket while open, else -1
