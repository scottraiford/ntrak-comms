#pragma once
// AES-128, single block, no mode. Enough for OCB2 and nothing more. Portable
// C so the Mumble client stays free of platform crypto; at ~500 blocks/s it
// does not need the S3's hardware AES.
#include <stdint.h>
typedef struct { uint8_t rk[176]; } aes128_t;
void aes128_set_key(aes128_t *a, const uint8_t key[16]);
void aes128_encrypt_block(const aes128_t *a, const uint8_t in[16], uint8_t out[16]);
void aes128_decrypt_block(const aes128_t *a, const uint8_t in[16], uint8_t out[16]);
