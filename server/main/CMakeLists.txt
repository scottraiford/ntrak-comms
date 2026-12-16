# One server, two boards: the target picks the board (main/board.h) and with it
# the network and the parts the board has.
idf_build_get_property(target IDF_TARGET)

set(srcs "server_main.c" "tls_identity.c" "control.c" "voice.c" "web.c" "config_nvs.c" "logsink.c" "net_mdns.c" "aes_hw.c")
set(incs ".")
set(requires esp_netif esp_event nvs_flash esp_http_server mbedtls app_update esp_timer json
             server_core server_config mumble_wire espressif__mdns)

if(target STREQUAL "esp32c6")
    # Seeed XIAO ESP32-C6: WiFi, the antenna switch, the status light, the button.
    list(APPEND srcs "board_xiao.c" "net_wifi.c" "status_led.c" "button.c")
    list(APPEND requires esp_wifi esp_driver_gpio esp_driver_ledc)
elseif(target STREQUAL "esp32p4")
    # Waveshare ESP32-P4-ETH: Ethernet, the Tailscale client and the speaker. The
    # speaker plays through the stations' own receive path - jitter buffer, mixer,
    # libopus - compiled from their sources: those files are platform-free (they
    # run in `make host-test`), the stations' audio component around them is not.
    set(audio "${CMAKE_CURRENT_LIST_DIR}/../../components/audio")
    list(APPEND srcs "board_p4eth.c" "net_eth.c" "tailscale.c" "speaker.c"
                     "${audio}/audio_pipeline.c" "${audio}/audio_aec.c" "${audio}/audio_gate.c" "${audio}/codec_libopus.c")
    list(APPEND incs "${audio}" "${CMAKE_CURRENT_LIST_DIR}/../../components/contracts/include")
    list(APPEND requires esp_eth bootloader_support camm2325__microlink
                         opus esp_driver_i2c esp_driver_i2s esp_driver_gpio espressif__esp_codec_dev)
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS ${incs}
    REQUIRES ${requires}
    # The page, and the stations' logo so the two pages look alike.
    EMBED_FILES "web/index.html" "../../components/station/web/logo.jpg"
)
