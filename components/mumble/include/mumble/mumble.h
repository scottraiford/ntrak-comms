#pragma once

// Mumble client: TLS control channel (protobuf), voice packet framing, server
// model. Returns plain ints, not esp_err_t, to stay host-buildable.
//
// v1 tunnels voice inside the TLS connection (UDPTunnel, message type 1) and
// skips OCB2 entirely. See docs/protocol.md.

#include <stdint.h>
#include "mumble/transport.h"
#include "contracts/audio_frame.h"

#define MUMBLE_OK           0
#define MUMBLE_ERR_UNIMPL (-1)

typedef struct mumble_client mumble_client_t;

typedef struct {
    const char *host;
    uint16_t    port;
    const char *username;
    const char *cert_sha256;   // pinned fingerprint; servers are self-signed
} mumble_config_t;

int  mumble_client_create(mumble_client_t **out,
                          const mumble_config_t *cfg,
                          const mumble_transport_t *transport);
int  mumble_client_poll(mumble_client_t *c);          // drives the state machine
int  mumble_join_channel(mumble_client_t *c, uint32_t channel_id);
int  mumble_send_voice(mumble_client_t *c, const audio_packet_t *pkt);
void mumble_client_destroy(mumble_client_t *c);
