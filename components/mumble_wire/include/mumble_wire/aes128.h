#pragma once
// AES-128, single block, no mode. Enough for OCB2 and nothing more. Portable
// C so both ends stay free of platform crypto; a platform with an AES engine
// may hand in its own block functions (aes128_use). The server needs one: it
// encrypts every relayed packet once per listener, and this byte-wise C spends
// ~35 us a block on a 400 MHz ESP32-P4.
#include <stdint.h>
typedef struct { uint8_t rk[176]; uint8_t key[16]; } aes128_t;
void aes128_set_key(aes128_t *a, const uint8_t key[16]);
void aes128_encrypt_block(const aes128_t *a, const uint8_t in[16], uint8_t out[16]);
void aes128_decrypt_block(const aes128_t *a, const uint8_t in[16], uint8_t out[16]);

// Block functions to use instead of the C ones, for every aes128_t (they get the
// raw key in a->key). Set once, before any key is in use; NULL restores the C.
// begin and end (either may be NULL) bracket the blocks of one packet, so an
// engine can be claimed and keyed once per packet rather than per block.
typedef struct {
    void (*encrypt_block)(const aes128_t *a, const uint8_t in[16], uint8_t out[16]);
    void (*decrypt_block)(const aes128_t *a, const uint8_t in[16], uint8_t out[16]);
    void (*begin)(const aes128_t *a);
    void (*end)(const aes128_t *a);
} aes128_backend_t;
void aes128_use(const aes128_backend_t *b);
void aes128_begin(const aes128_t *a);
void aes128_end(const aes128_t *a);

// The portable C, whatever aes128_use chose: for checking a backend against it.
void aes128_encrypt_block_c(const aes128_t *a, const uint8_t in[16], uint8_t out[16]);
void aes128_decrypt_block_c(const aes128_t *a, const uint8_t in[16], uint8_t out[16]);
