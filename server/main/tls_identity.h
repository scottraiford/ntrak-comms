#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "mbedtls/pk.h"
#include "mbedtls/x509_crt.h"

// The server's TLS identity: an ECDSA P-256 key and a self-signed certificate,
// made on the device the first time it boots and kept in NVS (namespace "tls").
// Stations pin the certificate's SHA-256, so it survives firmware updates; only
// erasing NVS makes a new one. Call after WiFi has started: the hardware RNG is
// a true random source only while the radio is on.
typedef struct {
    mbedtls_x509_crt   crt;
    mbedtls_pk_context key;
    uint8_t            sha256[32];
    char               sha256_hex[65];
} tls_identity_t;

esp_err_t tls_identity_load(tls_identity_t *id);
int tls_identity_rng(void *ctx, unsigned char *out, size_t len);   // for mbedTLS
