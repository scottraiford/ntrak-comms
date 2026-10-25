#pragma once
#include "esp_err.h"
#include "contracts/contracts.h"

// The remote-configuration page on port 80, served only in remote-configuration
// mode (docs/architecture.md, "Remote configuration and OTA"). Idempotent.
// Reads the snapshot and sends commands through the contracts like the touch UI
// does; `name` is the station's name for the page header.
esp_err_t station_web_start(const contracts_t *c, const char *name);
