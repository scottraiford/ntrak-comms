#pragma once
// Mumble's UDP cipher: OCB2 with AES-128, one byte of nonce and a 3-byte tag
// per packet (4 bytes of overhead), with the nonce-tracking rules every
// Mumble client and server implement, including the 2019 XEX* mitigation.
// A reimplementation of Mumble's CryptState in plain C.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "aes128.h"

typedef struct {
    aes128_t aes;
    uint8_t  encrypt_iv[16];           // our nonce; incremented per packet
    uint8_t  decrypt_iv[16];           // the server's nonce, as last seen
    uint8_t  decrypt_history[256];
    uint32_t good, late, lost, resync;
    bool     ready;
} mumble_crypt_t;

void mumble_crypt_init(mumble_crypt_t *c, const uint8_t key[16], const uint8_t client_nonce[16],
                       const uint8_t server_nonce[16]);
void mumble_crypt_set_decrypt_iv(mumble_crypt_t *c, const uint8_t server_nonce[16]);

// dst needs len + 4 bytes.
void mumble_crypt_encrypt(mumble_crypt_t *c, const uint8_t *plain, size_t len, uint8_t *dst);
// Returns false on a bad tag, a replay, or a nonce too far out of order.
// dst needs len - 4 bytes.
bool mumble_crypt_decrypt(mumble_crypt_t *c, const uint8_t *src, size_t len, uint8_t *dst);
