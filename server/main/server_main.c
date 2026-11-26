// ntrak-server: a Mumble server for the intercom stations, on a Seeed XIAO
// ESP32-C6 (docs/server.md). WiFi, then the TLS identity, the web page, and
// the server core with its control and voice tasks.

#include "board.h"
#include "control.h"
#include "net.h"
#include "status_led.h"
#include "tls_identity.h"
#include "web.h"

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include <stdio.h>

static const char *TAG = "server";

static void heap_line(const char *when)
{
    ESP_LOGI(TAG, "%s: heap free %u, min %u, largest block %u", when,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}

void app_main(void)
{
    board_init();
    status_led_start();                             // blinks until WiFi is up, then breathes
    ESP_LOGI(TAG, "ntrak-server %s", esp_app_get_description()->version);
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    // No health check to wait for yet (milestone 3 adds OTA): confirm the image at once.
    esp_ota_mark_app_valid_cancel_rollback();
    heap_line("boot");

    if (net_start() != ESP_OK) return;
    static tls_identity_t id;                       // after WiFi starts: the RNG needs the radio
    if (tls_identity_load(&id) != ESP_OK) return;
    if (web_start(&id) != ESP_OK) return;

    static srv_cfg_t cfg;                           // the configuration page is milestone 3
    srv_cfg_defaults(&cfg);
    cfg.max_users = CONTROL_MAX_CONNS - 4;          // a few connections over, so a full server can say so
    cfg.os = "ESP-IDF";
    cfg.os_version = esp_get_idf_version();
    snprintf(cfg.welcome, sizeof cfg.welcome, "ntrak-server %s", esp_app_get_description()->version);
    if (control_start(&id, &cfg) != ESP_OK) { ESP_LOGE(TAG, "the server did not start"); return; }
    heap_line("server up");

    // A status line every 10 s until WiFi is up, then every minute: `make server-log`
    // attaches without resetting the server, so it never sees the boot messages.
    bool was_up = false;
    for (int s = 0;; s++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        bool up = net_up();
        if (up && !was_up) heap_line("network up");
        was_up = up;
        if (s % (up ? 60 : 10) == 0) {
            control_stats_t st;
            control_stats(&st);
            TaskHandle_t v = xTaskGetHandle("voice"), c = xTaskGetHandle("control");
            char what[160];
            snprintf(what, sizeof what, "status: WiFi %s, %d users, %d connections, stack spare voice %u control %u, certificate %.16s...",
                     up ? net_ip() : "down", st.users, st.conns,
                     v ? (unsigned)uxTaskGetStackHighWaterMark(v) : 0, c ? (unsigned)uxTaskGetStackHighWaterMark(c) : 0,
                     id.sha256_hex);
            heap_line(what);
        }
    }
}
