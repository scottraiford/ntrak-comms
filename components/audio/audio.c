#include "audio/audio.h"
#include "esp_log.h"

static const char *TAG = "audio";

esp_err_t audio_start(const contracts_t *c)
{
    (void)c;
    ESP_LOGW(TAG, "audio_start: not implemented");
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t audio_set_sidetone_db(int db)
{
    (void)db;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t audio_set_mic_muted(bool muted)
{
    (void)muted;
    return ESP_ERR_NOT_SUPPORTED;
}
