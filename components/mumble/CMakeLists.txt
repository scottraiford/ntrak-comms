# Deliberately depends on NOTHING from ESP-IDF. Transport is injected, so this
# same source links against a host unit test with a mock or a plain socket.
# The protocol is being written from scratch against no reference
# implementation; those bugs are cheap to find on a Mac and miserable to find
# over a serial cable. Adding an IDF dependency here forfeits that.
idf_component_register(
    SRCS "mumble.c"
    INCLUDE_DIRS "include"
    REQUIRES contracts
)
