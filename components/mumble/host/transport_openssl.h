#pragma once
// Host-only: the injected transport backed by OpenSSL. Stands in for esp-tls.
#include "mumble/transport.h"
mumble_transport_t *transport_openssl_new(void);
void                transport_openssl_free(mumble_transport_t *t);
