#pragma once

#include "esp_err.h"
#include "server_config/server_config.h"

// The configuration in NVS, field by field through the table: the defaults,
// overlaid with whatever NVS holds (written by the page or by
// `make server-flash-config`). Saving writes every field; NVS skips a value
// that has not changed, and nothing saves except a person pressing Save.
void      config_load(server_config_t *c, uint16_t max_users_limit);
esp_err_t config_save(const server_config_t *c);
