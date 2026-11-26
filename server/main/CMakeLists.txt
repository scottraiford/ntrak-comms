idf_component_register(
    SRCS "server_main.c" "board_xiao.c" "net.c" "tls_identity.c" "tls_listener.c" "web.c"
    INCLUDE_DIRS "."
    REQUIRES esp_wifi esp_netif esp_event nvs_flash esp_http_server mbedtls app_update esp_driver_gpio esp_timer server_core
)
