#pragma once
#include <stdint.h>
#include "station_web_api.h"

// The remote-configuration page on the Mac: a small HTTP/1.1 server on its own
// thread, the same page and API as the device. Port 8080, since 80 needs root.
int station_web_mac_start(const station_web_io_t *io, const char *index_path, const char *logo_path, uint16_t port);
