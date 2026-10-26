#pragma once
// The injected Mumble transport on the device: esp-tls (mbedTLS). Pinning is
// the client's job; this only exposes the peer certificate's SHA-256.
#include "mumble/transport.h"
mumble_transport_t *station_transport_esp_new(void);

// Makes the read's wait return early, with nothing read, when `wake_fd` (an
// eventfd) or the UDP socket becomes readable - so a captured packet goes out
// and a received datagram comes in without waiting out the poll timeout.
void station_transport_esp_watch(mumble_transport_t *tr, int wake_fd, const mumble_udp_t *udp);
