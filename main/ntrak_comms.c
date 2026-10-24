// ntrak-comms — M5Stack CoreS3 / CoreS3 SE intercom station.
//
// Deliberately does nothing. Hardware is not on the bench yet, and board
// bring-up on CoreS3 is not a thing to write blind: the AXP2101 PMIC and
// AW9523B expander gate the rails that the stacked Module Audio depends on,
// and the onboard ES7210 has to be taken off the shared I2S bus before the
// module's ES8388 can drive it. See docs/hardware.md.
//
// This exists so `make build` and `make flash` are exercised end to end
// before any of that lands.

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "ntrak";

void app_main(void)
{
    ESP_LOGI(TAG, "ntrak-comms scaffold: no bring-up, idling");

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
