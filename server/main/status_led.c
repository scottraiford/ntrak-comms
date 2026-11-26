#include "status_led.h"
#include "board.h"
#include "control.h"
#include "net.h"

#include <math.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define STEP_MS        20
#define BREATH_MS    4000
#define LEVEL_FLOOR  0.08f      // breathing never quite goes dark: dark means not running
#define LEVEL_TOP    0.35f      // gentle, not a beacon
#define GAMMA        2.2f

static float perceived(float b) { return powf(b, GAMMA); }

static void led_task(void *arg)
{
    (void)arg;
    for (int tick = 0;; tick++) {
        uint32_t ms = (uint32_t)(esp_timer_get_time() / 1000);
        float level;
        if (!net_up()) {
            uint32_t half = net_ap_active() ? 500 : 125;
            level = (ms / half) % 2 ? perceived(LEVEL_TOP) : 0.0f;
        } else {
            int talking = 0;
            srv_t *s = control_core();
            if (s && tick % 5 == 0) { core_lock(); talking = srv_talking(s); core_unlock(); }
            static int was_talking;
            if (tick % 5 == 0) was_talking = talking;
            if (was_talking) {
                level = perceived(LEVEL_TOP);
            } else {
                float ph = (float)(ms % BREATH_MS) / BREATH_MS;
                float b = 0.5f - 0.5f * cosf(2.0f * 3.14159265f * ph);
                level = perceived(LEVEL_FLOOR + (LEVEL_TOP - LEVEL_FLOOR) * b);
            }
        }
        board_led(level);
        vTaskDelay(pdMS_TO_TICKS(STEP_MS));
    }
}

esp_err_t status_led_start(bool enabled)
{
    if (!enabled) { board_led(0); return ESP_OK; }
    return xTaskCreate(led_task, "led", 2048, NULL, 2, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
