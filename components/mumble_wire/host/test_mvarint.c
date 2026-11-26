#include "check.h"
#include "mumble_wire/mvarint.h"
#include <string.h>

static void rt(int64_t v, const char *hex)
{
    uint8_t buf[16];
    size_t n = mvarint_encode(buf, sizeof buf, v);
    CHECK(n > 0);
    // compare against expected bytes
    size_t want = strlen(hex) / 2;
    if (n != want) fprintf(stderr, "value %lld: encoded %zu bytes, expected %zu\n", (long long)v, n, want);
    CHECK(n == want);
    for (size_t i = 0; i < n; i++) {
        unsigned b; sscanf(hex + 2 * i, "%2x", &b);
        if (buf[i] != b) fprintf(stderr, "value %lld: byte %zu is %02x, expected %02x\n", (long long)v, i, buf[i], b);
        CHECK(buf[i] == b);
    }
    int64_t back = 0;
    CHECK(mvarint_decode(buf, n, &back) == n);
    CHECK(back == v);
    // every truncation must fail cleanly
    for (size_t k = 0; k < n; k++) CHECK(mvarint_decode(buf, k, &back) == 0);
}

int main(void)
{
    rt(0, "00");
    rt(1, "01");
    rt(127, "7f");
    rt(128, "8080");
    rt(0x3FFF, "bfff");
    rt(0x4000, "c04000");
    rt(0x1FFFFF, "dfffff");
    rt(0x200000, "e0200000");
    rt(0x0FFFFFFF, "efffffff");
    rt(0x10000000, "f010000000");
    rt(0xFFFFFFFFLL, "f0ffffffff");
    rt(0x100000000LL, "f40000000100000000");
    rt(-1, "fc");
    rt(-4, "ff");
    rt(-5, "f804");
    rt(-1000, "f883e7");
    rt(-0x100000000LL - 1, "f4fffffffeffffffff");   // too negative for the compact form: raw two's complement
    // no room
    uint8_t one[1];
    CHECK(mvarint_encode(one, 1, 128) == 0);
    CHECK(mvarint_encode(one, 0, 1) == 0);
    DONE();
}
