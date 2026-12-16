// ntrak-server: a Mumble server for the intercom stations (docs/server.md), on
// a Seeed XIAO ESP32-C6 or a Waveshare ESP32-P4-ETH (board.h). The configuration
// from NVS, the network (WiFi or the setup network; or Ethernet and Tailscale),
// the TLS identity, the web page, then the server core with its control and
// voice tasks.

#include "board.h"
#include "config_nvs.h"
#include "control.h"
#include "logsink.h"
#include "aes_hw.h"
#include "net.h"
#include "tls_identity.h"
#include "web.h"
#if BOARD_BUTTON
#include "button.h"
#endif
#if BOARD_LED
#include "status_led.h"
#endif
#if BOARD_TAILSCALE
#include "tailscale.h"
#endif
#if BOARD_SPEAKER
#include "speaker.h"
#endif
#if !BOARD_WIFI
#include "bootloader_random.h"
#endif

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "server_core/srv_syslog.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "server";

#define USERS_LIMIT        (CONTROL_MAX_CONNS - 4)     // a few connections over, so a full server can say so
// Rollback: an updated image boots PENDING_VERIFY. It is confirmed once it has
// had the network and the server up for CONFIRM_AFTER_MS; if that has not happened
// by ROLLBACK_AFTER_MS it restarts, and the bootloader returns to the old image.
#define CONFIRM_AFTER_MS   (60 * 1000)
#define ROLLBACK_AFTER_MS  (5 * 60 * 1000)

static void heap_line(const char *when)
{
    ESP_LOGI(TAG, "%s: heap free %u, min %u, largest block %u", when,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}

void app_main(void)
{
#if !BOARD_WIFI
    // The RNG gives true random numbers only while a noise source runs: the radio
    // once WiFi has started, or the SAR ADC. The bootloader switches the ADC off
    // before the app; a board with no radio turns it back on for good - the TLS
    // key, every TLS session and Tailscale's keys draw on it, and nothing else here
    // uses the ADC.
    bootloader_random_enable();
#endif
    logsink_init();                                 // from here on, console lines reach the page's log
    aes_hw_start();                                 // voice encryption on the AES engine, if it checks out
    board_init();
    ESP_LOGI(TAG, "ntrak-server %s", esp_app_get_description()->version);
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    static server_config_t conf;
    config_load(&conf, USERS_LIMIT);
#if BOARD_LED
    status_led_start(conf.led);                    // blinks until WiFi is up, then breathes
#endif

    esp_ota_img_states_t ota_state;
    bool pending = esp_ota_get_state_partition(esp_ota_get_running_partition(), &ota_state) == ESP_OK &&
                   ota_state == ESP_OTA_IMG_PENDING_VERIFY;
    if (pending) ESP_LOGW(TAG, "a new image: confirmed after %d s with %s, else rolled back after %d s",
                          CONFIRM_AFTER_MS / 1000, net_kind(), ROLLBACK_AFTER_MS / 1000);
    heap_line("boot");

    if (net_start(&conf) != ESP_OK) ESP_LOGE(TAG, "%s did not start", net_kind());
    logsink_start(&conf);
    static tls_identity_t id;                       // after the network starts: the RNG needs its noise source
    if (tls_identity_load(&id) != ESP_OK) return;
    if (web_start(&id, &conf, USERS_LIMIT) != ESP_OK) return;
    web_ota_open_at_boot();                         // upload open for 10 minutes only if someone reset it by hand

    static srv_cfg_t sc;
    server_config_to_srv(&conf, &sc);
    sc.os = "ESP-IDF";
    sc.os_version = esp_get_idf_version();
    sc.port = CONTROL_PORT;
    memcpy(sc.cert_sha256, id.sha256, sizeof sc.cert_sha256);     // discovery replies carry it
    if (control_start(&id, &sc) != ESP_OK) { ESP_LOGE(TAG, "the server did not start"); return; }
    net_advertise(conf.root, CONTROL_PORT);
#if BOARD_SPEAKER
    if (speaker_start() == ESP_OK) speaker_restore(control_core());   // the PA system as it was left
#endif
#if BOARD_BUTTON
    button_start();                                 // after WiFi: a short press blinks the address
#endif
    heap_line("server up");

    // A status line every 10 s until the network is up, then every minute: `make server-log`
    // attaches without resetting the server, so it never sees the boot messages.
    bool was_up = false;
    uint32_t up_since = 0;
    for (int s = 1;; s++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        uint32_t ms = (uint32_t)(esp_timer_get_time() / 1000);
        net_tick(ms);
        bool up = net_up();
#if BOARD_TAILSCALE
        if (up) ts_start(&conf);                    // once; it then follows the network by itself
        ts_tick();
#endif
        if (up && !was_up) {
            heap_line("network up");
            if (!up_since) {                            // the first time: the clock, and a boot line
                logsink_net_up();
                char m[200];
                size_t k = srv_syslog_kv(m, sizeof m, 0, "version", esp_app_get_description()->version);
                k = srv_syslog_kvn(m, sizeof m, k, "reset", (long)esp_reset_reason());
                k = srv_syslog_kv(m, sizeof m, k, "ip", net_ip());
                srv_syslog_kvn(m, sizeof m, k, "pending_verify", pending);
                logsink_line(SRV_LOG_NOTICE, "boot", m);
            }
            up_since = ms;
        }
        if (logsink_time_synced()) {
            char clock[40], m[80];
            if (logsink_clock(clock, sizeof clock)) {
                ESP_LOGI(TAG, "clock set: %s", clock);
                srv_syslog_kv(m, sizeof m, 0, "event", "synced");
                logsink_line(SRV_LOG_INFO, "time", m);
            }
        }
        was_up = up;
        if (pending && up && ms - up_since >= CONFIRM_AFTER_MS) {
            pending = false;
            ESP_LOGW(TAG, "image confirmed: %s", esp_err_to_name(esp_ota_mark_app_valid_cancel_rollback()));
            logsink_line(SRV_LOG_NOTICE, "rollback", "event=\"confirmed\"");
        }
        if (pending && !up_since && ms > ROLLBACK_AFTER_MS) {                 // never had the network at all
            ESP_LOGE(TAG, "no %s in %d s on a new image: restarting to roll back", net_kind(), ROLLBACK_AFTER_MS / 1000);
            esp_restart();
        }
        if (s % (up ? 60 : 10) == 0) {
            control_stats_t st;
            control_stats(&st);
            TaskHandle_t v = xTaskGetHandle("voice"), c = xTaskGetHandle("control");
            char what[224], extra[48] = "";
#if BOARD_WIFI
            if (net_ap_active()) snprintf(extra, sizeof extra, " (setup network open)");
#endif
#if BOARD_TAILSCALE
            static ts_status_t ts;                  // the login link is long
            ts_status(&ts);
            snprintf(extra, sizeof extra, ", tailnet %s", ts.on ? ts.address : ts.state);
#endif
            snprintf(what, sizeof what, "status: %s %s%s, %d users, %d connections, stack spare voice %u control %u, certificate %.16s...",
                     net_kind(), up ? net_ip() : "down", extra, st.users, st.conns,
                     v ? (unsigned)uxTaskGetStackHighWaterMark(v) : 0, c ? (unsigned)uxTaskGetStackHighWaterMark(c) : 0,
                     id.sha256_hex);
            heap_line(what);
        }
    }
}
