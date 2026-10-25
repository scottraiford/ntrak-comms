#pragma once
#include "esp_err.h"
#include "contracts/station_msg.h"

esp_err_t station_nvs_init(void);
void      station_nvs_defaults(station_config_t *cfg);
esp_err_t station_nvs_load(station_config_t *cfg);     // defaults, then whatever NVS holds
esp_err_t station_nvs_save(const station_config_t *cfg);

// The server's channel paths as last seen, so remote configuration (which never
// connects) can offer them. '\n'-joined blob under station/chans; the save skips
// an unchanged list.
esp_err_t station_nvs_save_channels(const station_channel_t *ch, int n);
int       station_nvs_load_channels(station_channel_t *ch, int max);

// The update-mode flag: set before the restart that enters update mode, cleared by the one that leaves it.
bool      station_nvs_update_flag(void);
esp_err_t station_nvs_set_update_flag(bool on);
