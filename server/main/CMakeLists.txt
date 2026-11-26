idf_component_register(
    SRCS "server_main.c" "board_xiao.c" "net.c" "tls_identity.c" "control.c" "voice.c" "web.c" "status_led.c" "config_nvs.c" "logsink.c" "button.c"
    INCLUDE_DIRS "."
    REQUIRES esp_wifi esp_netif esp_event nvs_flash esp_http_server mbedtls app_update esp_driver_gpio esp_driver_ledc
             esp_timer json server_core server_config espressif__mdns
    # The page, and the stations' logo so the two pages look alike.
    EMBED_FILES "web/index.html" "../../components/station/web/logo.jpg"
)
