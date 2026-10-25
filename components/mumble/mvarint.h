#pragma once

// Mumble's own variable-length integer, used inside voice packets. Not the
// protobuf varint: a prefix-coded scheme from Mumble's PacketDataStream.

#include <stddef.h>
#include <stdint.h>

size_t mvarint_encode(uint8_t *out, size_t cap, int64_t v);           // bytes written, 0 if no room
size_t mvarint_decode(const uint8_t *in, size_t len, int64_t *v);     // bytes consumed, 0 on error
