#include "config_nvs.h"

#include <string.h>
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "config";

void config_load(server_config_t *c, uint16_t max_users_limit)
{
    server_config_defaults(c, max_users_limit);
    size_t n;
    const scf_field_t *f = server_config_fields(&n);
    for (size_t i = 0; i < n; i++) {
        nvs_handle_t h;
        if (nvs_open(f[i].ns, NVS_READONLY, &h) != ESP_OK) continue;
        if (f[i].type == 's') {
            char buf[SRV_WELCOME_MAX];
            size_t len = sizeof buf;
            if (nvs_get_str(h, f[i].nvs_key, buf, &len) == ESP_OK && server_config_set_str(c, &f[i], buf))
                ESP_LOGW(TAG, "%s in NVS is not valid; using the default", f[i].key);
        } else if (f[i].type == 'h') {
            uint16_t v;
            if (nvs_get_u16(h, f[i].nvs_key, &v) == ESP_OK && server_config_set_int(c, &f[i], v, max_users_limit))
                ESP_LOGW(TAG, "%s in NVS (%u) is out of range; using the default", f[i].key, v);
        } else if (f[i].type == 'b') {
            uint8_t v;
            if (nvs_get_u8(h, f[i].nvs_key, &v) == ESP_OK && server_config_set_int(c, &f[i], v, max_users_limit))
                ESP_LOGW(TAG, "%s in NVS (%u) is out of range; using the default", f[i].key, v);
        }
        nvs_close(h);
    }
    const char *why = server_config_check(c);
    if (why) {
        ESP_LOGW(TAG, "channels in NVS rejected (%s): using the default channels", why);
        static server_config_t d;                   // 1.3 KB: on the main task's 3.5 KB stack it overflowed under snprintf
        server_config_defaults(&d, max_users_limit);
        memcpy(c->root, d.root, sizeof c->root);
        memcpy(c->lobby, d.lobby, sizeof c->lobby);
        memcpy(c->sub, d.sub, sizeof c->sub);
    }
}

esp_err_t config_save(const server_config_t *c)
{
    size_t n;
    const scf_field_t *f = server_config_fields(&n);
    esp_err_t err = ESP_OK;
    for (size_t i = 0; i < n && err == ESP_OK; i++) {
        nvs_handle_t h;
        err = nvs_open(f[i].ns, NVS_READWRITE, &h);
        if (err != ESP_OK) break;
        if (f[i].type == 's')      err = nvs_set_str(h, f[i].nvs_key, server_config_str(c, &f[i]));
        else if (f[i].type == 'h') err = nvs_set_u16(h, f[i].nvs_key, (uint16_t)server_config_int(c, &f[i]));
        else if (f[i].type == 'b') err = nvs_set_u8(h, f[i].nvs_key, (uint8_t)server_config_int(c, &f[i]));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
        if (err != ESP_OK) ESP_LOGE(TAG, "saving %s: %s", f[i].key, esp_err_to_name(err));
    }
    return err;
}
