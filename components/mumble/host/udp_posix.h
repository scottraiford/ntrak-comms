#pragma once
#include "mumble/transport.h"
mumble_udp_t *udp_posix_new(void);
void          udp_posix_free(mumble_udp_t *u);
