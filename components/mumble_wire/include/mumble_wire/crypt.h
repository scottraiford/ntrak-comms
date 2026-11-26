#pragma once
// Mumble's UDP cipher: OCB2 with AES-128, one byte of nonce and a 3-byte tag
// per packet (4 bytes of overhead), with the nonce-tracking rules every
// Mumble client and server implement, including the 2019 XEX* mitigation.
// A reimplementation of Mumble's CryptState in plain C.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "mumble_wire/aes128.h"

// The same state at both ends, mirrored: CryptSetup's client_nonce is the
// client's encrypt nonce and the server's decrypt nonce, and server_nonce the
// reverse. A client calls init(key, client_nonce, server_nonce), a server
// init(key, server_nonce, client_nonce).
typedef struct {
    aes128_t aes;
    uint8_t  encrypt_iv[16];           // our nonce; incremented per packet
    uint8_t  decrypt_iv[16];           // the peer's nonce, as last seen
    uint8_t  decrypt_history[256];
    uint32_t good, late, lost, resync;
    bool     ready;
} mumble_crypt_t;

void mumble_crypt_init(mumble_crypt_t *c, const uint8_t key[16], const uint8_t encrypt_nonce[16],
                       const uint8_t decrypt_nonce[16]);
// A resync: the peer sent its current nonce.
void mumble_crypt_set_decrypt_iv(mumble_crypt_t *c, const uint8_t peer_nonce[16]);

// dst needs len + 4 bytes.
void mumble_crypt_encrypt(mumble_crypt_t *c, const uint8_t *plain, size_t len, uint8_t *dst);
// Returns false on a bad tag, a replay, or a nonce too far out of order.
// dst needs len - 4 bytes.
bool mumble_crypt_decrypt(mumble_crypt_t *c, const uint8_t *src, size_t len, uint8_t *dst);
