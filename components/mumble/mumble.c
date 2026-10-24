#include "mumble/mumble.h"

// Nothing implemented. The connect state machine, varint framing and protobuf
// round-trips should land here with host unit tests alongside them.

int mumble_client_create(mumble_client_t **out,
                         const mumble_config_t *cfg,
                         const mumble_transport_t *transport)
{
    (void)out; (void)cfg; (void)transport;
    return MUMBLE_ERR_UNIMPL;
}

int mumble_client_poll(mumble_client_t *c) { (void)c; return MUMBLE_ERR_UNIMPL; }

int mumble_join_channel(mumble_client_t *c, uint32_t channel_id)
{
    (void)c; (void)channel_id;
    return MUMBLE_ERR_UNIMPL;
}

int mumble_send_voice(mumble_client_t *c, const audio_packet_t *pkt)
{
    (void)c; (void)pkt;
    return MUMBLE_ERR_UNIMPL;
}

void mumble_client_destroy(mumble_client_t *c) { (void)c; }
