# Mumble's wire format, shared by the station's client (components/mumble) and
# the server (server/): protobuf, Mumble's varint, AES-128 and the OCB2 voice
# cipher, the message type ids and the voice packet layout. Like the client it
# depends on NOTHING from ESP-IDF, so the host tests build it with plain cc.
idf_component_register(
    SRCS "pb.c" "mvarint.c" "aes128.c" "crypt.c" "discovery.c"
    INCLUDE_DIRS "include"
)
