// mDNS, on whichever network the board has (net.h).
#include "net.h"

#include "esp_log.h"
#include "mdns.h"

static const char *TAG = "net";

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
