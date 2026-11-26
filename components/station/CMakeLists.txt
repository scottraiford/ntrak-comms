# The coordinator, and the only component that knows the others exist.
# station_core.c is the logic, free of ESP-IDF, host-tested in host/.
# The rest is the device glue: NVS, WiFi, the esp-tls transport, the task.
idf_component_register(
    SRCS "station_core.c" "station_bridge.c" "station_esp.c" "station_nvs.c" "station_transport_esp.c" "station_udp_esp.c" "station_web_esp.c" "station_web_api.c" "station_syslog.c" "station_discover.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES contracts audio mumble ui nvs_flash
    PRIV_REQUIRES mumble_wire esp_wifi esp_netif esp_event esp-tls mbedtls esp_timer esp_ringbuf lwip esp_http_server app_update esp_app_format json vfs bsp
    EMBED_TXTFILES "web/index.html"
    EMBED_FILES "web/logo.jpg"
)
