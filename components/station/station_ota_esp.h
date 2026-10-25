#pragma once
#include "esp_err.h"

// Starts the update page on port 80. Idempotent; `name` is shown on the page.
esp_err_t station_ota_start(const char *name);
