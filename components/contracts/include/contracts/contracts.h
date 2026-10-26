#pragma once

// The handles `station` creates at init and hands to the other components.
// Passing this struct is how `audio` and `mumble` reach the data plane
// without depending on each other. Device-only (FreeRTOS); host builds use
// station_msg.h and touch.h directly.

#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/ringbuf.h"
#include "freertos/semphr.h"

#include "contracts/audio_frame.h"
#include "contracts/station_msg.h"
#include "contracts/touch.h"

typedef struct {
    RingbufHandle_t tx_ring;   // audio  -> mumble : encoded capture
    RingbufHandle_t rx_ring;   // mumble -> audio  : encoded playback, per session
    QueueHandle_t   cmd_q;     // ui -> station
    QueueHandle_t   evt_q;     // station -> ui
    station_snapshot_t *snapshot;        // owned by station; ui copies it under the mutex
    SemaphoreHandle_t   snapshot_mutex;
    void (*tx_wake)(void);     // audio calls it after queueing a packet: station's network wait returns at once
} contracts_t;
