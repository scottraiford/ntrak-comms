#include "mumble_wire/mvarint.h"

size_t mvarint_encode(uint8_t *out, size_t cap, int64_t v)
{
    if (cap == 0) return 0;
    if (v < 0) {
        uint64_t nv = (uint64_t)~v;                  // -1 -> 0, -4 -> 3, -5 -> 4
        if (nv <= 3) { out[0] = (uint8_t)(0xFC | nv); return 1; }
        if (nv < 0x100000000ULL) {
            out[0] = 0xF8;
            size_t n = mvarint_encode(out + 1, cap - 1, (int64_t)nv);
            return n ? n + 1 : 0;
        }
        // Falls through to the raw 64-bit form.
    }
    uint64_t u = (uint64_t)v;
    if (u < 0x80) { out[0] = (uint8_t)u; return 1; }
    if (u < 0x4000) {
        if (cap < 2) return 0;
        out[0] = (uint8_t)(0x80 | (u >> 8)); out[1] = (uint8_t)u; return 2;
    }
    if (u < 0x200000) {
        if (cap < 3) return 0;
        out[0] = (uint8_t)(0xC0 | (u >> 16)); out[1] = (uint8_t)(u >> 8); out[2] = (uint8_t)u; return 3;
    }
    if (u < 0x10000000) {
        if (cap < 4) return 0;
        out[0] = (uint8_t)(0xE0 | (u >> 24)); out[1] = (uint8_t)(u >> 16);
        out[2] = (uint8_t)(u >> 8); out[3] = (uint8_t)u; return 4;
    }
    if (u < 0x100000000ULL) {
        if (cap < 5) return 0;
        out[0] = 0xF0;
        for (int i = 0; i < 4; i++) out[1 + i] = (uint8_t)(u >> (24 - 8 * i));
        return 5;
    }
    if (cap < 9) return 0;
    out[0] = 0xF4;
    for (int i = 0; i < 8; i++) out[1 + i] = (uint8_t)(u >> (56 - 8 * i));
    return 9;
}

size_t mvarint_decode(const uint8_t *in, size_t len, int64_t *v)
{
    if (len == 0) return 0;
    uint8_t b = in[0];
    if ((b & 0x80) == 0x00) { *v = b & 0x7F; return 1; }
    if ((b & 0xC0) == 0x80) {
        if (len < 2) return 0;
        *v = ((int64_t)(b & 0x3F) << 8) | in[1]; return 2;
    }
    if ((b & 0xF0) == 0xF0) {
        switch (b & 0xFC) {
        case 0xF0: {
            if (len < 5) return 0;
            uint64_t u = 0;
            for (int i = 0; i < 4; i++) u = (u << 8) | in[1 + i];
            *v = (int64_t)u; return 5;
        }
        case 0xF4: {
            if (len < 9) return 0;
            uint64_t u = 0;
            for (int i = 0; i < 8; i++) u = (u << 8) | in[1 + i];
            *v = (int64_t)u; return 9;
        }
        case 0xF8: {
            int64_t t;
            size_t n = mvarint_decode(in + 1, len - 1, &t);
            if (!n) return 0;
            *v = ~t; return n + 1;
        }
        default: // 0xFC
            *v = ~(int64_t)(b & 0x03); return 1;
        }
    }
    if ((b & 0xF0) == 0xE0) {
        if (len < 4) return 0;
        *v = ((int64_t)(b & 0x0F) << 24) | ((int64_t)in[1] << 16) | ((int64_t)in[2] << 8) | in[3];
        return 4;
    }
    // (b & 0xE0) == 0xC0
    if (len < 3) return 0;
    *v = ((int64_t)(b & 0x1F) << 16) | ((int64_t)in[1] << 8) | in[2];
    return 3;
}
