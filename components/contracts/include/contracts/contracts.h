#pragma once

// The handles `station` creates at init and hands to the other components.
// Passing this struct is how `audio` and `mumble` reach the data plane
// without depending on each other.

#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/ringbuf.h"

#include "contracts/audio_frame.h"
#include "contracts/station_msg.h"

typedef struct {
    RingbufHandle_t tx_ring;   // audio  -> mumble : encoded capture
    RingbufHandle_t rx_ring;   // mumble -> audio  : encoded playback, per session
    QueueHandle_t   cmd_q;     // ui/audio -> station
    QueueHandle_t   evt_q;     // station  -> ui
} contracts_t;
