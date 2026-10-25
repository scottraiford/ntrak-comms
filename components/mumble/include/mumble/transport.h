#pragma once

// Injected transport. On the device this wraps esp-tls; on the host it wraps
// OpenSSL. The client never sees a socket. Keep this header free of platform
// types.

#include <stddef.h>
#include <stdint.h>

typedef struct mumble_transport {
    void *ctx;
    // 0 on success, <0 on failure. Blocking; performs the TLS handshake.
    int (*connect)(void *ctx, const char *host, uint16_t port);
    // >0 bytes read, 0 nothing arrived within timeout_ms, <0 closed or failed.
    int (*read)(void *ctx, void *buf, size_t len, uint32_t timeout_ms);
    // 0 once every byte is written, <0 on failure.
    int (*write)(void *ctx, const void *buf, size_t len);
    void (*close)(void *ctx);
    // SHA-256 of the peer's certificate, 32 bytes, valid after connect; or
    // NULL if the transport cannot provide it. Used for pinning.
    const uint8_t *(*peer_cert_sha256)(void *ctx);
} mumble_transport_t;
