#include "ui/ui.h"
#include "esp_log.h"

static const char *TAG = "ui";

esp_err_t ui_start(const contracts_t *c)
{
    (void)c;
    ESP_LOGW(TAG, "ui_start: not implemented");
    return ESP_ERR_NOT_SUPPORTED;
}

void ui_publish(const station_snapshot_t *snap) { (void)snap; }
