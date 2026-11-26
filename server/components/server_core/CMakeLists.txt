# The server's core: users, channels, the control protocol and voice routing.
# Like the station's client it depends on NOTHING from ESP-IDF - the glue
# (server/main) owns TLS and sockets - so `make server-test` builds it with
# plain cc against the stations' own client.
idf_component_register(
    SRCS "server.c" "msg.c" "srv_syslog.c" "srv_logring.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    PRIV_REQUIRES mumble_wire
)
