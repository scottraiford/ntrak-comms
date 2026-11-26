#pragma once

// Milestone 0: the memory measurement (docs/server.md, "Milestone 0"). Accepts
// TLS connections on the Mumble port and holds them open, echoing whatever a
// client sends, so `make server-load` can read the heap at every client count.
// Its shape - one task, non-blocking sockets, one select(), one handshake at a
// time, admission by free heap - is the control task's; the protocol replaces
// the echo in milestone 1.

#include <stdint.h>
#include "esp_err.h"
#include "tls_identity.h"

#define TLS_PORT              64738
#define TLS_HEAP_RESERVE      (40 * 1024)   // refuse a client below this much free heap
#define TLS_HANDSHAKE_MS      10000         // a handshake that takes longer is dropped
#define TLS_TASK_STACK        8192

typedef struct {
    int      clients;          // handshake complete, connected now
    int      handshaking;      // 0 or 1: one at a time
    uint32_t accepted, refused, failed, closed;
    uint32_t handshake_ms_last, handshake_ms_max;
} tls_listener_stats_t;

esp_err_t tls_listener_start(const tls_identity_t *id);
void tls_listener_stats(tls_listener_stats_t *out);
