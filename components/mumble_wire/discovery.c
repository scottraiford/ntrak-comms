#include "mumble_wire/discovery.h"
#include <string.h>

static const uint8_t PROBE[5] = { 'N', 'T', 'R', 'K', '?' }, REPLY[5] = { 'N', 'T', 'R', 'K', '!' };

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint16_t get16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t get32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

size_t ntrk_probe_encode(uint8_t *b, size_t cap, uint32_t nonce)
{
    if (cap < NTRK_PROBE_LEN) return 0;
    memcpy(b, PROBE, 5);
    b[5] = NTRK_DISCOVERY_VERSION;
    put32(b + 6, nonce);
    return NTRK_PROBE_LEN;
}

// A later version may append fields; this one reads what it knows.
bool ntrk_probe_decode(const uint8_t *p, size_t n, uint32_t *nonce)
{
    if (n < NTRK_PROBE_LEN || memcmp(p, PROBE, 5) || p[5] < 1) return false;
    *nonce = get32(p + 6);
    return true;
}

size_t ntrk_reply_encode(uint8_t *b, size_t cap, const ntrk_reply_t *r)
{
    size_t nl = strnlen(r->name, NTRK_NAME_MAX - 1);
    size_t n = 5 + 1 + 4 + 2 + 2 + 2 + 32 + 1 + nl;
    if (cap < n) return 0;
    memcpy(b, REPLY, 5);
    b[5] = NTRK_DISCOVERY_VERSION;
    put32(b + 6, r->nonce);
    put16(b + 10, r->port);
    put16(b + 12, r->users);
    put16(b + 14, r->max_users);
    memcpy(b + 16, r->sha256, 32);
    b[48] = (uint8_t)nl;
    memcpy(b + 49, r->name, nl);
    return n;
}

bool ntrk_reply_decode(const uint8_t *p, size_t n, ntrk_reply_t *r)
{
    if (n < 49 || memcmp(p, REPLY, 5) || p[5] < 1) return false;
    size_t nl = p[48];
    if (nl >= NTRK_NAME_MAX || 49 + nl > n) return false;
    memset(r, 0, sizeof *r);
    r->nonce = get32(p + 6);
    r->port = get16(p + 10);
    r->users = get16(p + 12);
    r->max_users = get16(p + 14);
    memcpy(r->sha256, p + 16, 32);
    memcpy(r->name, p + 49, nl);
    for (size_t i = 0; i < nl; i++) if ((unsigned char)r->name[i] < 0x20) r->name[i] = '?';
    return r->port != 0;
}

static int nib(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool ntrk_hex_sha256(const char *hex, uint8_t out[32])
{
    if (!hex || strlen(hex) != 64) return false;
    for (int i = 0; i < 32; i++) {
        int hi = nib(hex[2 * i]), lo = nib(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)(hi << 4 | lo);
    }
    return true;
}
