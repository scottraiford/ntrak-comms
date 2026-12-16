#include "button.h"
#include "board.h"
#include "logsink.h"
#include "net.h"
#include "status_led.h"
#include "web.h"

#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "server_core/srv_syslog.h"

static const char *TAG = "button";

#define POLL_MS     20
#define DEBOUNCE    2           // polls in a row before a change counts

// The last number of the address people would type: the network's if joined,
// the setup network's (192.168.4.1) if not.
static void blink_address(void)
{
    const char *ip = net_ip();
    const char *last = ip[0] ? strrchr(ip, '.') : NULL;
    const char *digits = last ? last + 1 : (net_ap_active() ? "1" : "0");
    ESP_LOGI(TAG, "short press: blinking %s (%s)", digits, ip[0] ? ip : net_ap_active() ? "192.168.4.1" : "no address");
    status_led_digits(digits);
}

static void open_upload(void)
{
    web_ota_open(WEB_OTA_OPEN_S);
    ESP_LOGW(TAG, "held: firmware upload open for %d s", WEB_OTA_OPEN_S);
    char m[80];
    size_t n = srv_syslog_kv(m, sizeof m, 0, "event", "opened");
    srv_syslog_kvn(m, sizeof m, n, "seconds", WEB_OTA_OPEN_S);
    logsink_line(SRV_LOG_NOTICE, "ota", m);
}

static void open_setup_network(void)
{
    net_ap_force(NET_AP_FORCE_S);
    ESP_LOGW(TAG, "held long: setup network %s open for %d s", net_ap_ssid(), NET_AP_FORCE_S);
    char m[96];
    size_t n = srv_syslog_kv(m, sizeof m, 0, "event", "opened");
    n = srv_syslog_kv(m, sizeof m, n, "network", net_ap_ssid());
    srv_syslog_kvn(m, sizeof m, n, "seconds", NET_AP_FORCE_S);
    logsink_line(SRV_LOG_NOTICE, "setup", m);
}

// Acts on release, by how long it was held; the LED marks each threshold as it passes.
static void button_task(void *arg)
{
    (void)arg;
    bool down = false;
    int same = 0, marked = 0;          // thresholds already flashed during this press
    uint32_t since = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
        uint32_t ms = (uint32_t)(esp_timer_get_time() / 1000);
        bool now = board_button_pressed();
        if (now != down) {
            if (++same < DEBOUNCE) continue;
            same = 0;
            down = now;
            if (down) { since = ms; marked = 0; continue; }
            uint32_t held = ms - since;
            if (held >= BUTTON_VERY_LONG_MS) open_setup_network();
            else if (held >= BUTTON_LONG_MS) open_upload();
            else if (held < BUTTON_SHORT_MS) blink_address();
            continue;
        }
        same = 0;
        if (!down) continue;
        if (marked == 0 && ms - since >= BUTTON_LONG_MS) { marked = 1; status_led_flash(3); }
        if (marked == 1 && ms - since >= BUTTON_VERY_LONG_MS) { marked = 2; status_led_flash(10); }
    }
}

esp_err_t button_start(void)
{
    return xTaskCreate(button_task, "button", 3072, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
