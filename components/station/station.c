#include "station/station.h"
#include "esp_log.h"

static const char *TAG = "station";

// Not written. The session state machine (docs/architecture.md) and the
// reconnect policy live here: six wall-mounted units must self-heal without
// anyone walking over to them.

esp_err_t station_init(contracts_t *out)
{
    (void)out;
    ESP_LOGW(TAG, "station_init: not implemented");
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t station_start(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}
