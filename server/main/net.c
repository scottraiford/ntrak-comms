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
#include "board.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "logsink.h"
#include "mdns.h"
#include "server_core/srv_syslog.h"

static const char *TAG = "net";

static volatile bool up, ap_on, have_network;
static volatile int64_t ap_force_until_us;            // the button: open even with WiFi up
static char ip[16], ap_ssid[33], net_ssid[33];
static esp_netif_t *ap_netif;
static uint8_t ant_mode;
static volatile bool need_survey, ant_external, surveyed;
static int8_t survey_builtin = NET_RSSI_NONE, survey_external = NET_RSSI_NONE;
static wifi_ap_record_t joined;
static volatile bool joined_unlogged;

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    if (id == WIFI_EVENT_STA_START) {
        if (!have_network) return;
        if (ant_mode == NET_ANT_AUTO) need_survey = true;       // net_tick surveys, then connects
        else esp_wifi_connect();
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        bool was_up = up;
        if (up) ESP_LOGW(TAG, "WiFi lost (reason %d), reconnecting", d ? d->reason : 0);
        up = false;
        ip[0] = 0;
        // Lost after being joined, with the antenna on automatic: measure again first.
        // While the setup network is open, retrying at once would keep the radio
        // hopping channels and the setup network unusable: net_tick retries slowly.
        if (have_network && was_up && ant_mode == NET_ANT_AUTO) need_survey = true;
        else if (have_network && !ap_on) esp_wifi_connect();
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
    wifi_ap_record_t ap = { 0 };
    esp_wifi_sta_get_ap_info(&ap);
    ESP_LOGI(TAG, "WiFi up: %s, access point " MACSTR " on channel %u, %d dBm", ip, MAC2STR(ap.bssid), ap.primary, ap.rssi);
    joined = ap;                                        // logged from net_tick: not from the event task
    joined_unlogged = true;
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

// The network's strongest signal on the antenna in use: a scan for its name alone.
static int8_t strongest(void)
{
    wifi_scan_config_t sc = { .ssid = (uint8_t *)net_ssid, .show_hidden = true, .scan_type = WIFI_SCAN_TYPE_ACTIVE,
                              .scan_time.active = { .min = 60, .max = 120 } };
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) return NET_RSSI_NONE;
    uint16_t n = 0;
    esp_wifi_scan_get_ap_num(&n);
    wifi_ap_record_t *recs = calloc(n ? n : 1, sizeof *recs);
    if (!recs) { esp_wifi_clear_ap_list(); return NET_RSSI_NONE; }
    esp_wifi_scan_get_ap_records(&n, recs);
    int best = NET_RSSI_NONE;
    for (int i = 0; i < n; i++) if (!strcmp((const char *)recs[i].ssid, net_ssid) && recs[i].rssi > best) best = recs[i].rssi;
    free(recs);
    return (int8_t)best;
}

static void use_antenna(bool external)
{
    board_antenna(external);
    ant_external = external;
}

// Both antennas, one scan each, nobody connected: the external one only if clearly stronger.
static void survey(void)
{
    use_antenna(false);
    vTaskDelay(pdMS_TO_TICKS(20));
    int8_t a = strongest();
    use_antenna(true);
    vTaskDelay(pdMS_TO_TICKS(20));
    int8_t b = strongest();
    bool ext = b != NET_RSSI_NONE && b >= a + NET_ANT_MARGIN_DB;
    use_antenna(ext);
    survey_builtin = a;
    survey_external = b;
    surveyed = true;
    ESP_LOGI(TAG, "antenna survey: built-in %d dBm, external %d dBm: using the %s", a, b, ext ? "external" : "built-in");
    char m[120];
    size_t k = srv_syslog_kv(m, sizeof m, 0, "event", "antenna");
    k = srv_syslog_kv(m, sizeof m, k, "using", ext ? "external" : "built-in");
    k = srv_syslog_kvn(m, sizeof m, k, "builtin_dbm", a);
    srv_syslog_kvn(m, sizeof m, k, "external_dbm", b);
    logsink_line(SRV_LOG_INFO, "wifi", m);
}

void net_antenna(net_antenna_t *out)
{
    wifi_ap_record_t ap;
    *out = (net_antenna_t){ .mode = ant_mode, .external = ant_external, .surveyed = surveyed,
                            .survey_builtin = survey_builtin, .survey_external = survey_external };
    if (up && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) out->rssi = ap.rssi;
}

void net_ap_force(uint32_t seconds) { ap_force_until_us = esp_timer_get_time() + (int64_t)seconds * 1000000; }

void net_tick(uint32_t uptime_ms)
{
    if (joined_unlogged) {
        joined_unlogged = false;
        char b[18], m[120];
        snprintf(b, sizeof b, MACSTR, MAC2STR(joined.bssid));
        size_t k = srv_syslog_kv(m, sizeof m, 0, "event", "joined");
        k = srv_syslog_kv(m, sizeof m, k, "ap", b);
        k = srv_syslog_kvn(m, sizeof m, k, "channel", joined.primary);
        k = srv_syslog_kvn(m, sizeof m, k, "dbm", joined.rssi);
        srv_syslog_kv(m, sizeof m, k, "antenna", ant_external ? "external" : "built-in");
        logsink_line(SRV_LOG_INFO, "wifi", m);
    }
    if (need_survey && have_network && !up) {
        need_survey = false;
        survey();                                       // ~3 s; nobody is connected
        esp_wifi_connect();
    }
    bool forced = esp_timer_get_time() < ap_force_until_us;
    if (forced || (!up && (!have_network || uptime_ms > NET_AP_AFTER_MS))) ap_open();
    else if (up) ap_close();
    // With the setup network open the station side retries slowly (see on_wifi), forced or not.
    if (ap_on && have_network && !up && uptime_ms / 1000 % 30 == 0) esp_wifi_connect();
}

esp_err_t net_start(const char *ssid, const char *psk, uint8_t antenna)
{
    ant_mode = antenna <= NET_ANT_EXTERNAL ? antenna : NET_ANT_AUTO;
    use_antenna(ant_mode == NET_ANT_EXTERNAL);
    snprintf(net_ssid, sizeof net_ssid, "%s", ssid ? ssid : "");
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
        // Join the strongest access point with this name, not the first one found: a
        // mesh network has several, and the first can be the far one.
        wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
        wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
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
