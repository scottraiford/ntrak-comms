#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "mdns.h"

static const char *TAG = "net";

static volatile bool up, ap_on, have_network;
static volatile int64_t ap_force_until_us;            // the button: open even with WiFi up
static char ip[16], ap_ssid[33];
static esp_netif_t *ap_netif;

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    if (id == WIFI_EVENT_STA_START) {
        if (have_network) esp_wifi_connect();
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        if (up) ESP_LOGW(TAG, "WiFi lost (reason %d), reconnecting", d ? d->reason : 0);
        up = false;
        ip[0] = 0;
        // While the setup network is open, retrying at once would keep the radio
        // hopping channels and the setup network unusable: net_tick retries slowly.
        if (have_network && !ap_on) esp_wifi_connect();
    } else if (id == WIFI_EVENT_AP_STACONNECTED) {
        ESP_LOGI(TAG, "a device joined %s", ap_ssid);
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

static void ap_open(void)
{
    if (ap_on) return;
    if (!ap_netif) ap_netif = esp_netif_create_default_wifi_ap();
    wifi_config_t ac = { 0 };
    memcpy(ac.ap.ssid, ap_ssid, strlen(ap_ssid));
    ac.ap.ssid_len = (uint8_t)strlen(ap_ssid);
    ac.ap.authmode = WIFI_AUTH_OPEN;
    ac.ap.max_connection = 2;
    ac.ap.channel = 1;                         // with a network joined, the AP follows its channel
    esp_wifi_set_mode(WIFI_MODE_APSTA);
    esp_wifi_set_config(WIFI_IF_AP, &ac);
    ap_on = true;
    ESP_LOGW(TAG, "%s: opened %s, the page is at http://192.168.4.1/",
             up ? "the button" : have_network ? "no address yet" : "no network configured", ap_ssid);
}

static void ap_close(void)
{
    if (!ap_on) return;
    esp_wifi_set_mode(WIFI_MODE_STA);
    ap_on = false;
    ESP_LOGI(TAG, "joined the network: closed %s", ap_ssid);
}

void net_ap_force(uint32_t seconds) { ap_force_until_us = esp_timer_get_time() + (int64_t)seconds * 1000000; }

void net_tick(uint32_t uptime_ms)
{
    bool forced = esp_timer_get_time() < ap_force_until_us;
    if (forced || (!up && (!have_network || uptime_ms > NET_AP_AFTER_MS))) ap_open();
    else if (up) ap_close();
    // With the setup network open the station side retries slowly (see on_wifi), forced or not.
    if (ap_on && have_network && !up && uptime_ms / 1000 % 30 == 0) esp_wifi_connect();
}

esp_err_t net_start(const char *ssid, const char *psk)
{
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(ap_ssid, sizeof ap_ssid, NET_HOSTNAME "-%02X%02X", mac[4], mac[5]);
    have_network = ssid && ssid[0];

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(sta, NET_HOSTNAME);
    wifi_init_config_t wic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wic));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));    // the configuration lives in our own NVS keys
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    if (have_network) {
        wifi_config_t wc = { 0 };
        snprintf((char *)wc.sta.ssid, sizeof wc.sta.ssid, "%s", ssid);
        snprintf((char *)wc.sta.password, sizeof wc.sta.password, "%s", psk ? psk : "");
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
        ESP_LOGI(TAG, "joining '%s' as %s", ssid, NET_HOSTNAME);
    }
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    esp_err_t err = esp_wifi_start();
    if (!have_network) ap_open();
    return err;
}

bool net_up(void) { return up; }
const char *net_ip(void) { return ip; }
bool net_ap_active(void) { return ap_on; }
const char *net_ap_ssid(void) { return ap_ssid; }

int net_scan(net_ap_t *out, int cap)
{
    wifi_scan_config_t sc = { .show_hidden = false };
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) return -1;
    uint16_t n = 0;
    esp_wifi_scan_get_ap_num(&n);
    wifi_ap_record_t *recs = calloc(n ? n : 1, sizeof *recs);
    if (!recs) { esp_wifi_clear_ap_list(); return -1; }
    esp_wifi_scan_get_ap_records(&n, recs);
    int k = 0;
    for (int i = 0; i < n && k < cap; i++) {
        if (!recs[i].ssid[0]) continue;
        bool dup = false;
        for (int j = 0; j < k && !dup; j++) dup = !strcmp(out[j].ssid, (const char *)recs[i].ssid);
        if (dup) continue;
        snprintf(out[k].ssid, sizeof out[k].ssid, "%s", (const char *)recs[i].ssid);
        out[k].rssi = recs[i].rssi;
        out[k].secure = recs[i].authmode != WIFI_AUTH_OPEN;
        k++;
    }
    free(recs);
    return k;
}

esp_err_t net_advertise(const char *name, uint16_t mumble_port)
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK) { ESP_LOGE(TAG, "mdns_init: %s", esp_err_to_name(err)); return err; }
    mdns_hostname_set(NET_HOSTNAME);
    mdns_instance_name_set(name);
    err = mdns_service_add(name, "_mumble", "_tcp", mumble_port, NULL, 0);
    if (err == ESP_OK) err = mdns_service_add(name, "_http", "_tcp", 80, NULL, 0);
    if (err != ESP_OK) ESP_LOGE(TAG, "mdns_service_add: %s", esp_err_to_name(err));
    else ESP_LOGI(TAG, "advertising %s.local: _mumble._tcp %u and _http._tcp 80 as '%s'", NET_HOSTNAME, mumble_port, name);
    return err;
}
