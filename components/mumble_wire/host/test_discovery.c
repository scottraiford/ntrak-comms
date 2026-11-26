// The discovery probe and reply: round trips, the layout, and what is refused.
#include "check.h"
#include "mumble_wire/discovery.h"
#include <string.h>

int main(void)
{
    uint8_t b[NTRK_REPLY_MAX + 8];
    uint32_t nonce = 0;
    CHECK(ntrk_probe_encode(b, sizeof b, 0xA1B2C3D4) == NTRK_PROBE_LEN);
    CHECK(!memcmp(b, "NTRK?\x01\xA1\xB2\xC3\xD4", 10));
    CHECK(ntrk_probe_decode(b, NTRK_PROBE_LEN, &nonce) && nonce == 0xA1B2C3D4);
    CHECK(!ntrk_probe_decode(b, 9, &nonce));                        // short
    uint8_t ping[12] = { 0 };
    CHECK(!ntrk_probe_decode(ping, sizeof ping, &nonce));           // Mumble's own ping is not a probe
    CHECK(ntrk_probe_encode(b, 9, 1) == 0);

    ntrk_reply_t r = { .nonce = 7, .port = 64738, .users = 3, .max_users = 44 }, d;
    for (int i = 0; i < 32; i++) r.sha256[i] = (uint8_t)(0xF0 + i);
    strcpy(r.name, "ntrak");
    size_t n = ntrk_reply_encode(b, sizeof b, &r);
    CHECK(n == 49 + 5);
    CHECK(!memcmp(b, "NTRK!\x01", 6) && b[10] == 0xFC && b[11] == 0xE2 && b[48] == 5);
    CHECK(ntrk_reply_decode(b, n, &d));
    CHECK(d.nonce == 7 && d.port == 64738 && d.users == 3 && d.max_users == 44 && !strcmp(d.name, "ntrak"));
    CHECK(!memcmp(d.sha256, r.sha256, 32));
    CHECK(!ntrk_reply_decode(b, n - 1, &d));                        // the name runs past the end
    CHECK(!ntrk_probe_decode(b, n, &nonce));                        // a reply is not a probe
    b[48] = NTRK_NAME_MAX;
    CHECK(!ntrk_reply_decode(b, sizeof b, &d));                     // a name too long for the struct
    CHECK(ntrk_reply_encode(b, 40, &r) == 0);

    memset(r.name, 'x', sizeof r.name);                             // not terminated: cut to 31
    n = ntrk_reply_encode(b, sizeof b, &r);
    CHECK(n == 49 + 31 && n <= NTRK_REPLY_MAX && ntrk_reply_decode(b, n, &d) && strlen(d.name) == 31);

    uint8_t fp[32];
    CHECK(ntrk_hex_sha256("78ebf6633504be79e693f069c6271f1c4f36a9228e1a5b7befcc4c98d9953dba", fp));
    CHECK(fp[0] == 0x78 && fp[31] == 0xba);
    CHECK(ntrk_hex_sha256("78EBF6633504BE79E693F069C6271F1C4F36A9228E1A5B7BEFCC4C98D9953DBA", fp) && fp[1] == 0xeb);
    CHECK(!ntrk_hex_sha256("78eb", fp) && !ntrk_hex_sha256(NULL, fp));
    CHECK(!ntrk_hex_sha256("zz ebf6633504be79e693f069c6271f1c4f36a9228e1a5b7befcc4c98d9953dba", fp));
    DONE();
}
