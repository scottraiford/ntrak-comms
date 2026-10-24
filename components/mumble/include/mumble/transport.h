#pragma once

// Injected transport. On the device this is esp-tls; in a host test it is a
// socket or a mock. Keep this header free of platform types.

#include <stddef.h>
#include <stdint.h>

typedef struct mumble_transport {
    void *ctx;
    int (*connect)(void *ctx, const char *host, uint16_t port);
    int (*read)  (void *ctx, void *buf, size_t len);   // bytes, or <0 on error
    int (*write) (void *ctx, const void *buf, size_t len);
    void (*close)(void *ctx);
} mumble_transport_t;
