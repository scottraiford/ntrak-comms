#pragma once
// The injected Mumble transport on the device: esp-tls (mbedTLS). Pinning is
// the client's job; this only exposes the peer certificate's SHA-256.
#include "mumble/transport.h"
mumble_transport_t *station_transport_esp_new(void);
