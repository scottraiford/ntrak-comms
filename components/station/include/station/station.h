#pragma once

// Owns session state and policy: reconnect backoff, what a tap means in the
// current state, whether the mic may be live. Creates the ring buffers and
// queues, then hands them to the other components.

#include "esp_err.h"
#include "contracts/contracts.h"

#define STATION_TASK_CORE      0
#define STATION_TASK_PRIORITY 10

// Creates the contracts (ring buffers, queues) and loads NVS config.
esp_err_t station_init(contracts_t *out);

// Starts the coordinator task. Call after audio/mumble/ui have started.
esp_err_t station_start(void);
