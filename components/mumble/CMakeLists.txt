# Deliberately depends on NOTHING from ESP-IDF. Transport and clock are
# injected, so this same source links against the host unit tests and the
# host CLI (components/mumble/host/, built by `make host-test` / `make
# host-cli`). The protocol is written from scratch against no reference
# implementation; those bugs are cheap to find on a Mac and miserable to find
# over a serial cable. Adding an IDF dependency here forfeits that. The wire
# format it shares with the server is components/mumble_wire.
idf_component_register(
    SRCS "mumble.c" "proto.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    PRIV_REQUIRES mumble_wire
)
