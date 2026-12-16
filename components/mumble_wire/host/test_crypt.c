#include "check.h"
#include "mumble_wire/aes128.h"
#include "mumble_wire/crypt.h"
#include <string.h>

// A backend that counts its calls and hands them to the C, as a hardware one
// would to its engine: it gets the raw key in a->key.
static int hw_enc, hw_dec, hw_key_ok, hw_open, hw_opens;
static const uint8_t *want_key;
static void hw_encrypt(const aes128_t *a, const uint8_t in[16], uint8_t out[16])
{ hw_enc++; hw_key_ok += !memcmp(a->key, want_key, 16); aes128_encrypt_block_c(a, in, out); }
static void hw_decrypt(const aes128_t *a, const uint8_t in[16], uint8_t out[16])
{ hw_dec++; aes128_decrypt_block_c(a, in, out); }
static void hw_begin(const aes128_t *a) { hw_open++; hw_opens++; }
static void hw_end(const aes128_t *a)   { hw_open--; }

int main(void)
{
    // FIPS-197 C.1: AES-128 single block.
    const uint8_t key[16] = { 0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f };
    const uint8_t pt[16]  = { 0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff };
    const uint8_t ct[16]  = { 0x69,0xc4,0xe0,0xd8,0x6a,0x7b,0x04,0x30,0xd8,0xcd,0xb7,0x80,0x70,0xb4,0xc5,0x5a };
    aes128_t a;
    uint8_t out[16], back[16];
    aes128_set_key(&a, key);
    aes128_encrypt_block(&a, pt, out);
    CHECK(!memcmp(out, ct, 16));
    aes128_decrypt_block(&a, ct, back);
    CHECK(!memcmp(back, pt, 16));

    // Round trips through OCB2 at every length that matters: a voice packet is
    // a few dozen bytes, pings are two, and block boundaries are the edge.
    uint8_t cn[16] = { 0 }, sn[16] = { 0 };
    for (int i = 0; i < 16; i++) { cn[i] = (uint8_t)(0x10 + i); sn[i] = (uint8_t)(0xa0 + i); }
    mumble_crypt_t tx, rx;
    mumble_crypt_init(&tx, key, cn, sn);     // the client: encrypts with cn, decrypts with sn
    mumble_crypt_init(&rx, key, sn, cn);     // the server: the mirror image
    uint8_t plain[200], enc[204], dec[200];
    for (int i = 0; i < 200; i++) plain[i] = (uint8_t)(i * 7 + 3);
    static const size_t lens[] = { 1, 2, 15, 16, 17, 31, 32, 33, 60, 100, 200 };
    for (size_t k = 0; k < sizeof lens / sizeof lens[0]; k++) {
        mumble_crypt_encrypt(&tx, plain, lens[k], enc);
        CHECK(mumble_crypt_decrypt(&rx, enc, lens[k] + 4, dec));
        CHECK(!memcmp(dec, plain, lens[k]));
    }
    CHECK(rx.good == 11 && rx.lost == 0 && rx.late == 0);

    // A flipped ciphertext bit fails the tag; a flipped tag byte fails the tag.
    mumble_crypt_encrypt(&tx, plain, 40, enc);
    enc[10] ^= 1;
    CHECK(!mumble_crypt_decrypt(&rx, enc, 44, dec));
    enc[10] ^= 1; enc[2] ^= 1;
    CHECK(!mumble_crypt_decrypt(&rx, enc, 44, dec));
    enc[2] ^= 1;
    CHECK(mumble_crypt_decrypt(&rx, enc, 44, dec));           // and the pristine packet still works after the rejects

    // Replay is rejected; a lost packet is counted; a late one is accepted once.
    uint8_t p1[44], p2[44], p3[44];
    mumble_crypt_encrypt(&tx, plain, 40, p1);
    mumble_crypt_encrypt(&tx, plain, 40, p2);
    mumble_crypt_encrypt(&tx, plain, 40, p3);
    CHECK(mumble_crypt_decrypt(&rx, p1, 44, dec));
    CHECK(!mumble_crypt_decrypt(&rx, p1, 44, dec));            // replay
    CHECK(mumble_crypt_decrypt(&rx, p3, 44, dec));             // p2 skipped
    CHECK(rx.lost == 1);
    CHECK(mumble_crypt_decrypt(&rx, p2, 44, dec));             // p2 arrives late
    CHECK(rx.late == 1);
    CHECK(!mumble_crypt_decrypt(&rx, p2, 44, dec));            // and not twice

    // Nonce wrap: 300 packets cross the one-byte counter boundary cleanly.
    for (int i = 0; i < 300; i++) {
        mumble_crypt_encrypt(&tx, plain, 20, enc);
        CHECK(mumble_crypt_decrypt(&rx, enc, 24, dec));
        CHECK(!memcmp(dec, plain, 20));
    }

    // Plaintext that trips the XEX* mitigation (second-to-last block all zero
    // but its last byte) still round-trips through our own pair, bit flip and all.
    memset(plain, 0, 32); plain[15] = 7; plain[16] = 9;
    mumble_crypt_encrypt(&tx, plain, 17, enc);
    CHECK(mumble_crypt_decrypt(&rx, enc, 21, dec));
    CHECK(dec[0] == 1 && !memcmp(dec + 1, plain + 1, 16));    // the flipped bit is the mitigation working

    // A backend: every block goes through it, with the raw key, and OCB2 still
    // round-trips; NULL hands blocks back to the C.
    static const aes128_backend_t hw = { hw_encrypt, hw_decrypt, hw_begin, hw_end };
    want_key = key;
    aes128_use(&hw);
    aes128_encrypt_block(&a, pt, out);
    CHECK(!memcmp(out, ct, 16) && hw_enc == 1 && hw_key_ok == 1);
    for (int i = 0; i < 200; i++) plain[i] = (uint8_t)(i * 5 + 1);
    mumble_crypt_encrypt(&tx, plain, 60, enc);
    CHECK(mumble_crypt_decrypt(&rx, enc, 64, dec) && !memcmp(dec, plain, 60));
    CHECK(hw_enc == 10 && hw_dec == 3 && hw_key_ok == hw_enc);   // 1 + 6 to seal 60 bytes + 3 to open; three whole blocks decrypted
    CHECK(hw_opens == 2 && hw_open == 0);                        // one claim per packet each way, both released
    aes128_use(NULL);
    int before = hw_enc;
    aes128_encrypt_block(&a, pt, out);
    CHECK(!memcmp(out, ct, 16) && hw_enc == before);
    DONE();
}
