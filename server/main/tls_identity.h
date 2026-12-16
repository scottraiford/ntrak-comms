#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "mbedtls/pk.h"
#include "mbedtls/x509_crt.h"

// The server's TLS identity: an ECDSA P-256 key and a self-signed certificate,
// made on the device the first time it boots and kept in NVS (namespace "tls").
// Stations pin the certificate's SHA-256, so it survives firmware updates; it
// changes only when NVS is erased or someone asks the page for a new one. Call
// once the RNG has its noise source (main/server_main.c).
//
// The certificate is v3 with basic constraints, key usage and extended key
// usage (TLS server). Firmware before these were added wrote an empty
// extensions field - invalid DER that Apple's TLS rejects ("OSStatus error
// -9810" in Mumble for iOS) though OpenSSL and desktop Mumble accept it. Such a
// certificate is kept, so stations' pins hold, and marked `flawed`: the page
// offers to reissue it.
typedef struct {
    mbedtls_x509_crt   crt;
    mbedtls_pk_context key;
    uint8_t            sha256[32];
    char               sha256_hex[65];
    bool               flawed;          // the empty extensions field (above)
} tls_identity_t;

esp_err_t tls_identity_load(tls_identity_t *id);

// A new certificate for the same key, stored in NVS and used from the next
// restart: its SHA-256, which stations must pin anew, into `next_hex`. The
// running server keeps serving the old one until then.
esp_err_t tls_identity_reissue(const tls_identity_t *id, char next_hex[65]);
int tls_identity_rng(void *ctx, unsigned char *out, size_t len);   // for mbedTLS
