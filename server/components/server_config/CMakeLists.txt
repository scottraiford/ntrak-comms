# The server's configuration table, free of ESP-IDF: server/main loads and
# saves it in NVS and renders it as JSON; `make server-test` checks it on the Mac.
idf_component_register(
    SRCS "server_config.c"
    INCLUDE_DIRS "include"
    REQUIRES server_core
)
