// NVS layout per docs/ui.md §6: namespaces wifi, station, ch0..ch3, audio.
#include "station_nvs.h"
#include "contracts/station_config.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include <string.h>
#include <stdio.h>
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
    cfg->sidetone_db = -12;            // "Medium" in the UI presets
    cfg->initial_volume = STATION_VOLUME_BOOT;
    cfg->echo_cancel = 1;
    snprintf(cfg->ntp_server, sizeof cfg->ntp_server, "pool.ntp.org");
    snprintf(cfg->timezone, sizeof cfg->timezone, "EST5EDT,M3.2.0,M11.1.0");
    cfg->syslog_port = 514;
    cfg->led_brightness = 100;
    cfg->gate_level_dbfs = STATION_GATE_LEVEL_DEFAULT;
    cfg->gate_attack_ms = STATION_GATE_ATTACK_DEFAULT;
    cfg->gate_hold_ms = STATION_GATE_HOLD_DEFAULT;
    cfg->gate_release_ms = STATION_GATE_RELEASE_DEFAULT;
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
        get_str(h, "tokens", cfg->access_tokens, sizeof cfg->access_tokens);
        station_tokens_normalize(cfg->access_tokens, sizeof cfg->access_tokens, cfg->access_tokens);   // a hand-made image may be loose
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
        nvs_get_i8(h, "sidetone_db", &cfg->sidetone_db);
        nvs_get_u8(h, "init_vol", &cfg->initial_volume);
        nvs_get_u8(h, "ptt_mode", &cfg->ptt_mode);
        nvs_get_u8(h, "aec", &cfg->echo_cancel);
        nvs_get_u8(h, "gate", &cfg->gate);
        nvs_get_i8(h, "gate_lvl", &cfg->gate_level_dbfs);
        nvs_get_u16(h, "gate_att", &cfg->gate_attack_ms);
        nvs_get_u16(h, "gate_hold", &cfg->gate_hold_ms);
        nvs_get_u16(h, "gate_rel", &cfg->gate_release_ms);
        nvs_close(h);
    }
    if (nvs_open("system", NVS_READONLY, &h) == ESP_OK) {
        get_str(h, "ntp", cfg->ntp_server, sizeof cfg->ntp_server);
        get_str(h, "tz", cfg->timezone, sizeof cfg->timezone);
        get_str(h, "syslog", cfg->syslog_host, sizeof cfg->syslog_host);
        nvs_get_u16(h, "syslog_port", &cfg->syslog_port);
        // Saved before Syslog to existed: a host meant send there, none meant off.
        if (nvs_get_u8(h, "syslog_to", &cfg->syslog_to) != ESP_OK)
            cfg->syslog_to = cfg->syslog_host[0] ? STATION_SYSLOG_ADDRESS : STATION_SYSLOG_OFF;
        nvs_get_u8(h, "led_bright", &cfg->led_brightness);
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
    nvs_set_str(h, "tokens", cfg->access_tokens);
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
    nvs_set_u8(h, "init_vol", cfg->initial_volume);
    nvs_set_u8(h, "ptt_mode", cfg->ptt_mode);
    nvs_set_u8(h, "aec", cfg->echo_cancel);
    nvs_set_u8(h, "gate", cfg->gate);
    nvs_set_i8(h, "gate_lvl", cfg->gate_level_dbfs);
    nvs_set_u16(h, "gate_att", cfg->gate_attack_ms);
    nvs_set_u16(h, "gate_hold", cfg->gate_hold_ms);
    nvs_set_u16(h, "gate_rel", cfg->gate_release_ms);
    nvs_erase_key(h, "volume");                 // the old live-volume key; Initial volume replaces it
    nvs_set_i8(h, "sidetone_db", cfg->sidetone_db);
    nvs_commit(h); nvs_close(h);

    if ((err = nvs_open("system", NVS_READWRITE, &h)) != ESP_OK) return err;
    nvs_set_str(h, "ntp", cfg->ntp_server);
    nvs_set_str(h, "tz", cfg->timezone);
    nvs_set_str(h, "syslog", cfg->syslog_host);
    nvs_set_u16(h, "syslog_port", cfg->syslog_port);
    nvs_set_u8(h, "syslog_to", cfg->syslog_to);
    nvs_set_u8(h, "led_bright", cfg->led_brightness);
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

static size_t join_channels(const station_channel_t *ch, int n, char *out, size_t cap)
{
    size_t len = 0;
    for (int i = 0; i < n && len < cap; i++)
        len += (size_t)snprintf(out + len, cap - len, "%s%s", i ? "\n" : "", ch[i].path);
    return len < cap ? len : cap - 1;
}

esp_err_t station_nvs_save_channels(const station_channel_t *ch, int n)
{
    static char *buf, *old;                              // PSRAM, kept: 1 KB each
    const size_t cap = STATION_CHANNELS_MAX * sizeof ch->path;
    if (!buf) { buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); old = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
    if (!buf || !old) return ESP_ERR_NO_MEM;
    size_t len = join_channels(ch, n, buf, cap);
    nvs_handle_t h;
    esp_err_t err = nvs_open("station", NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    size_t old_len = cap;
    if (nvs_get_blob(h, "chans", old, &old_len) == ESP_OK && old_len == len + 1 && !memcmp(old, buf, len + 1)) { nvs_close(h); return ESP_OK; }
    err = nvs_set_blob(h, "chans", buf, len + 1);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

int station_nvs_load_channels(station_channel_t *ch, int max)
{
    const size_t cap = STATION_CHANNELS_MAX * sizeof ch->path;
    char *buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return 0;
    nvs_handle_t h;
    size_t len = cap;
    int n = 0;
    if (nvs_open("station", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_blob(h, "chans", buf, &len) == ESP_OK && len > 1) {
            buf[len - 1] = 0;
            for (char *p = buf; p && *p && n < max; ) {
                char *nl = strchr(p, '\n');
                if (nl) *nl = 0;
                snprintf(ch[n++].path, sizeof ch[n - 1].path, "%s", p);
                p = nl ? nl + 1 : NULL;
            }
        }
        nvs_close(h);
    }
    free(buf);
    return n;
}
