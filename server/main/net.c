#include "net.h"

#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs.h"

static const char *TAG = "net";
#define HOSTNAME "ntrak-server"

static volatile bool up;
static char ip[16];

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    if (id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        if (up) ESP_LOGW(TAG, "WiFi lost (reason %d), reconnecting", d ? d->reason : 0);
        up = false;
        ip[0] = 0;
        esp_wifi_connect();
    }
}

static void on_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id;
    ip_event_got_ip_t *e = data;
    snprintf(ip, sizeof ip, IPSTR, IP2STR(&e->ip_info.ip));
    up = true;
    wifi_ap_record_t ap;
    int rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
    ESP_LOGI(TAG, "WiFi up: %s (RSSI %d dBm)", ip, rssi);
}

esp_err_t net_start(void)
{
    wifi_config_t wc = { 0 };
    nvs_handle_t h;
    size_t n1 = sizeof wc.sta.ssid, n2 = sizeof wc.sta.password;
    if (nvs_open("wifi", NVS_READONLY, &h) != ESP_OK ||
        nvs_get_str(h, "ssid", (char *)wc.sta.ssid, &n1) != ESP_OK) {
        ESP_LOGE(TAG, "no WiFi network in NVS: make server-flash-config");
        return ESP_ERR_NOT_FOUND;
    }
    if (nvs_get_str(h, "psk", (char *)wc.sta.password, &n2) != ESP_OK) wc.sta.password[0] = 0;
    nvs_close(h);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(sta, HOSTNAME);
    wifi_init_config_t wic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wic));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_LOGI(TAG, "joining '%s' as %s", (const char *)wc.sta.ssid, HOSTNAME);
    return esp_wifi_start();
}

bool net_up(void) { return up; }
const char *net_ip(void) { return ip; }
