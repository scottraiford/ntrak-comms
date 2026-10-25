// NVS layout per docs/ui.md §6: namespaces wifi, station, ch0..ch3, audio.
#include "station_nvs.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "nvs";

esp_err_t station_nvs_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "erasing NVS (%s)", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    return err;
}

void station_nvs_defaults(station_config_t *cfg)
{
    memset(cfg, 0, sizeof *cfg);
    uint8_t mac[6] = { 0 };
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(cfg->name, sizeof cfg->name, "station-%02x%02x", mac[4], mac[5]);
    cfg->port = 64738;
    cfg->bitrate = 32000;
    cfg->volume = 80;
    cfg->sidetone_db = -12;            // "Medium" in the UI presets
    for (int i = 0; i < STATION_BUTTONS; i++) {
        snprintf(cfg->buttons[i].label, sizeof cfg->buttons[i].label, "Button %d", i + 1);
        cfg->buttons[i].color = (uint8_t)(i * 2);
    }
}

static void get_str(nvs_handle_t h, const char *key, char *dst, size_t cap)
{
    size_t len = cap;
    if (nvs_get_str(h, key, dst, &len) != ESP_OK) return;   // keep the default
}

esp_err_t station_nvs_load(station_config_t *cfg)
{
    station_nvs_defaults(cfg);
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READONLY, &h) == ESP_OK) {
        get_str(h, "ssid", cfg->wifi_ssid, sizeof cfg->wifi_ssid);
        get_str(h, "psk", cfg->wifi_psk, sizeof cfg->wifi_psk);
        nvs_close(h);
    }
    if (nvs_open("station", NVS_READONLY, &h) == ESP_OK) {
        get_str(h, "name", cfg->name, sizeof cfg->name);
        get_str(h, "host", cfg->host, sizeof cfg->host);
        get_str(h, "cert_fp", cfg->cert_fp, sizeof cfg->cert_fp);
        nvs_get_u16(h, "port", &cfg->port);
        nvs_close(h);
    }
    for (int i = 0; i < STATION_BUTTONS; i++) {
        char ns[4] = { 'c', 'h', (char)('0' + i), 0 };
        if (nvs_open(ns, NVS_READONLY, &h) != ESP_OK) continue;
        get_str(h, "label", cfg->buttons[i].label, sizeof cfg->buttons[i].label);
        get_str(h, "channel", cfg->buttons[i].channel, sizeof cfg->buttons[i].channel);
        nvs_get_u8(h, "color", &cfg->buttons[i].color);
        nvs_close(h);
    }
    if (nvs_open("audio", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u32(h, "bitrate", &cfg->bitrate);
        nvs_get_u8(h, "volume", &cfg->volume);
        nvs_get_i8(h, "sidetone_db", &cfg->sidetone_db);
        nvs_close(h);
    }
    return ESP_OK;
}

esp_err_t station_nvs_save(const station_config_t *cfg)
{
    nvs_handle_t h;
    esp_err_t err;
    if ((err = nvs_open("wifi", NVS_READWRITE, &h)) != ESP_OK) return err;
    nvs_set_str(h, "ssid", cfg->wifi_ssid);
    nvs_set_str(h, "psk", cfg->wifi_psk);
    nvs_commit(h); nvs_close(h);

    if ((err = nvs_open("station", NVS_READWRITE, &h)) != ESP_OK) return err;
    nvs_set_str(h, "name", cfg->name);
    nvs_set_str(h, "host", cfg->host);
    nvs_set_str(h, "cert_fp", cfg->cert_fp);
    nvs_set_u16(h, "port", cfg->port);
    nvs_commit(h); nvs_close(h);

    for (int i = 0; i < STATION_BUTTONS; i++) {
        char ns[4] = { 'c', 'h', (char)('0' + i), 0 };
        if ((err = nvs_open(ns, NVS_READWRITE, &h)) != ESP_OK) return err;
        nvs_set_str(h, "label", cfg->buttons[i].label);
        nvs_set_str(h, "channel", cfg->buttons[i].channel);
        nvs_set_u8(h, "color", cfg->buttons[i].color);
        nvs_commit(h); nvs_close(h);
    }

    if ((err = nvs_open("audio", NVS_READWRITE, &h)) != ESP_OK) return err;
    nvs_set_u32(h, "bitrate", cfg->bitrate);
    nvs_set_u8(h, "volume", cfg->volume);
    nvs_set_i8(h, "sidetone_db", cfg->sidetone_db);
    nvs_commit(h); nvs_close(h);
    ESP_LOGI(TAG, "configuration saved");
    return ESP_OK;
}

bool station_nvs_update_flag(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open("station", NVS_READONLY, &h) != ESP_OK) return false;
    nvs_get_u8(h, "update", &v);
    nvs_close(h);
    return v != 0;
}

esp_err_t station_nvs_set_update_flag(bool on)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open("station", NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = on ? nvs_set_u8(h, "update", 1) : nvs_erase_key(h, "update");
    if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}
