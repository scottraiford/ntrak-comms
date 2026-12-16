#pragma once

// The device glue around the server core (docs/server.md, "Milestone 2").
//
// Control task: accepts TLS connections on the Mumble port, one handshake at a
// time and outside the core's lock (a handshake is ~100 ms of ECC on this
// core), then hands each connection's plaintext to the core under the lock.
// Voice task (voice.c), at a higher priority: one UDP socket, the lock per
// datagram. Every call into the core, and every TLS read or write on an
// established connection, happens with the lock held - mbedTLS contexts are
// not thread-safe, and the core writes to connections from either task.
//
// Admission: a client is refused while free heap is below CONTROL_HEAP_RESERVE
// or CONTROL_MAX_CONNS connections are open. Sockets run out before memory
// does (milestone 0): lwIP has CONFIG_LWIP_MAX_SOCKETS of them, and this leaves
// CONTROL_SOCKETS_KEPT for the listeners, UDP, the web page and syslog - and on
// a board with Tailscale, its six (WireGuard, STUN, the coordination server and
// the relay, with room for a reconnect overlapping).

#include <stdint.h>
#include "esp_err.h"
#include "board.h"
#include "server_core/server.h"
#include "tls_identity.h"

#define CONTROL_PORT          64738
#define CONTROL_HEAP_RESERVE  (40 * 1024)
#define CONTROL_SOCKETS_KEPT  (10 + (BOARD_TAILSCALE ? 6 : 0))
#define CONTROL_MAX_CONNS     (CONFIG_LWIP_MAX_SOCKETS - CONTROL_SOCKETS_KEPT)
#define CONTROL_HANDSHAKE_MS  10000
#define CONTROL_SEND_WAIT_MS  100       // a client not reading for this long is dropped
#define CONTROL_TASK_STACK    8192
#define CONTROL_TASK_PRIO     5

typedef struct {
    int      conns;            // TLS connections up (users, and any not yet authenticated)
    int      handshaking;      // 0 or 1
    int      users;            // authenticated, from the core
    uint32_t accepted, refused, failed, closed;
    uint32_t handshake_ms_last, handshake_ms_max;
} control_stats_t;

esp_err_t control_start(const tls_identity_t *id, const srv_cfg_t *cfg);
void control_stats(control_stats_t *out);

// The core and its lock, for the voice task and the web page.
srv_t *control_core(void);
void core_lock(void);
void core_unlock(void);
