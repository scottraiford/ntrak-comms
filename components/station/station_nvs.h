#pragma once
#include "esp_err.h"
#include "contracts/station_msg.h"

esp_err_t station_nvs_init(void);
void      station_nvs_defaults(station_config_t *cfg);
esp_err_t station_nvs_load(station_config_t *cfg);     // defaults, then whatever NVS holds
esp_err_t station_nvs_save(const station_config_t *cfg);
