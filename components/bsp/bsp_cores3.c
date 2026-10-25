#include "bsp/bsp.h"
#include "esp_log.h"

static const char *TAG = "bsp";

// Not written: the AXP2101/AW9523B register sequences are not something to
// guess at, and no hardware has been on the bench..

esp_err_t bsp_init(void)
{
    ESP_LOGW(TAG, "bsp_init: not implemented");
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t bsp_display_init(bsp_display_t *out)
{
    (void)out;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t bsp_touch_read(touch_point_t *pts, int max, int *count)
{
    (void)pts; (void)max;
    *count = 0;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t bsp_audio_init(bsp_audio_t *out, int sample_rate)
{
    (void)out; (void)sample_rate;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t bsp_speaker_set_muted(bool muted)
{
    (void)muted;
    return ESP_ERR_NOT_SUPPORTED;
}
