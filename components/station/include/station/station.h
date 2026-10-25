#pragma once

// Owns session state and policy: reconnect backoff, what a tap means in the
// current state, whether the mic may be live. Creates the ring buffers and
// queues, then hands them to the other components. The logic is in
// station_core.c (host-tested); this is the device entry point.

#include "esp_err.h"
#include "contracts/contracts.h"

#define STATION_TASK_CORE      0
#define STATION_TASK_PRIORITY 10
#define STATION_TASK_STACK    (12 * 1024)   // the TLS handshake runs on this task

// Creates the contracts (ring buffers, queues, snapshot), initialises NVS and
// WiFi, loads the configuration and starts the boot flow.
esp_err_t station_init(contracts_t *out);

// Starts the coordinator task. Call after audio and ui have started.
esp_err_t station_start(void);

// True when this boot is an update-mode boot (docs/architecture.md, "OTA"):
// main skips audio, the glue skips the Mumble client, and the station serves
// its update page once WiFi is up. Valid after station_init.
bool station_update_mode(void);
