// ntrak-server: a Mumble server for the intercom stations, on a Seeed XIAO
// ESP32-C6. Milestone 0 (docs/server.md): WiFi, the web server and a TLS
// listener that holds connections open, so the free heap can be measured at
// every client count before any protocol is written.

#include "board.h"
#include "net.h"
#include "tls_identity.h"
#include "tls_listener.h"
#include "web.h"

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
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
    ESP_LOGI(TAG, "ntrak-server %s", esp_app_get_description()->version);
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    // Milestone 0 has no health check to wait for: confirm the image at once.
    esp_ota_mark_app_valid_cancel_rollback();
    heap_line("boot");

    if (net_start() != ESP_OK) return;
    heap_line("WiFi started");

    static tls_identity_t id;                       // after WiFi starts: the RNG needs the radio
    if (tls_identity_load(&id) != ESP_OK) return;
    if (web_start(&id) != ESP_OK) return;
    heap_line("web up");
    if (tls_listener_start(&id) != ESP_OK) return;

    // A status line every 10 s until WiFi is up, then every minute: `make server-log`
    // attaches without resetting the server, so it never sees the boot messages.
    bool was_up = false;
    for (int s = 0;; s++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        bool up = net_up();
        if (up && !was_up) heap_line("network up");
        was_up = up;
        if (s % (up ? 60 : 10) == 0) {
            tls_listener_stats_t st;
            tls_listener_stats(&st);
            char what[96];
            snprintf(what, sizeof what, "status: WiFi %s, %d clients, certificate %.16s...",
                     up ? net_ip() : "down", st.clients, id.sha256_hex);
            heap_line(what);
        }
    }
}
