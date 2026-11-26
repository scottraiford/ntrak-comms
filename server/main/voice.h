#pragma once

#include <stddef.h>
#include "esp_err.h"
#include "server_core/server.h"

// The voice port: one UDP socket on the Mumble port, read by its own task at a
// higher priority than the control task. Each datagram goes to the core under
// its lock. voice_send is the core's udp_send.
#define VOICE_TASK_STACK  8192        // it may write a tunnelled packet through mbedTLS; high-water mark in the status line
#define VOICE_TASK_PRIO   7

esp_err_t voice_start(uint16_t port);
int voice_send(const srv_addr_t *to, const void *buf, size_t len);
