#include "mumble_wire/crypt.h"
#include <string.h>

#define BS 16

static void xor16(uint8_t *d, const uint8_t *a, const uint8_t *b) { for (int i = 0; i < BS; i++) d[i] = a[i] ^ b[i]; }

// Doubling in GF(2^128), big-endian: shift left by one bit, reduce by 0x87.
static void s2(uint8_t *b)
{
    uint8_t carry = b[0] >> 7;
    for (int i = 0; i < BS - 1; i++) b[i] = (uint8_t)((b[i] << 1) | (b[i + 1] >> 7));
    b[BS - 1] = (uint8_t)((b[BS - 1] << 1) ^ (carry * 0x87));
}

// x * 3 = x ^ (x * 2)
static void s3(uint8_t *b)
{
    uint8_t t[BS];
    memcpy(t, b, BS);
    s2(t);
    xor16(b, b, t);
}

static void ocb_encrypt(mumble_crypt_t *c, const uint8_t *plain, uint8_t *enc, size_t len,
                        const uint8_t *nonce, uint8_t *tag)
{
    uint8_t delta[BS], checksum[BS] = { 0 }, tmp[BS], pad[BS];
    aes128_encrypt_block(&c->aes, nonce, delta);
    while (len > BS) {
        // Counter-cryptanalysis (eprint 2019/311 §9): an attack needs the
        // second-to-last block to be all zero but its last byte. Flip a bit
        // in such a block so the forgery cannot be built from our output.
        bool flip = false;
        if (len - BS <= BS) {
            uint8_t sum = 0;
            for (int i = 0; i < BS - 1; i++) sum |= plain[i];
            if (sum == 0) flip = true;
        }
        s2(delta);
        xor16(tmp, delta, plain);
        if (flip) tmp[0] ^= 1;
        aes128_encrypt_block(&c->aes, tmp, tmp);
        xor16(enc, delta, tmp);
        xor16(checksum, checksum, plain);
        if (flip) checksum[0] ^= 1;
        len -= BS; plain += BS; enc += BS;
    }
    s2(delta);
    memset(tmp, 0, BS);
    uint32_t bits = (uint32_t)(len * 8);
    tmp[12] = (uint8_t)(bits >> 24); tmp[13] = (uint8_t)(bits >> 16); tmp[14] = (uint8_t)(bits >> 8); tmp[15] = (uint8_t)bits;
    xor16(tmp, tmp, delta);
    aes128_encrypt_block(&c->aes, tmp, pad);
    memcpy(tmp, plain, len);
    memcpy(tmp + len, pad + len, BS - len);
    xor16(checksum, checksum, tmp);
    xor16(tmp, pad, tmp);
    memcpy(enc, tmp, len);
    s3(delta);
    xor16(tmp, delta, checksum);
    aes128_encrypt_block(&c->aes, tmp, tag);
}

static bool ocb_decrypt(mumble_crypt_t *c, const uint8_t *enc, uint8_t *plain, size_t len,
                        const uint8_t *nonce, uint8_t *tag)
{
    uint8_t delta[BS], checksum[BS] = { 0 }, tmp[BS], pad[BS];
    bool ok = true;
    aes128_encrypt_block(&c->aes, nonce, delta);
    while (len > BS) {
        s2(delta);
        xor16(tmp, delta, enc);
        aes128_decrypt_block(&c->aes, tmp, tmp);
        xor16(plain, delta, tmp);
        // The mitigation's receiving side: such a block cannot be genuine.
        if (len - BS <= BS) {
            uint8_t sum = 0;
            for (int i = 0; i < BS - 1; i++) sum |= plain[i];
            if (sum == 0) ok = false;
        }
        xor16(checksum, checksum, plain);
        len -= BS; enc += BS; plain += BS;
    }
    s2(delta);
    memset(tmp, 0, BS);
    uint32_t bits = (uint32_t)(len * 8);
    tmp[12] = (uint8_t)(bits >> 24); tmp[13] = (uint8_t)(bits >> 16); tmp[14] = (uint8_t)(bits >> 8); tmp[15] = (uint8_t)bits;
    xor16(tmp, tmp, delta);
    aes128_encrypt_block(&c->aes, tmp, pad);
    memset(tmp, 0, BS);
    memcpy(tmp, enc, len);
    xor16(tmp, tmp, pad);
    xor16(checksum, checksum, tmp);
    memcpy(plain, tmp, len);
    s3(delta);
    xor16(tmp, delta, checksum);
    aes128_encrypt_block(&c->aes, tmp, tag);
    return ok;
}

void mumble_crypt_init(mumble_crypt_t *c, const uint8_t key[16], const uint8_t encrypt_nonce[16],
                       const uint8_t decrypt_nonce[16])
{
    memset(c, 0, sizeof *c);
    aes128_set_key(&c->aes, key);
    memcpy(c->encrypt_iv, encrypt_nonce, 16);
    memcpy(c->decrypt_iv, decrypt_nonce, 16);
    c->ready = true;
}

void mumble_crypt_set_decrypt_iv(mumble_crypt_t *c, const uint8_t peer_nonce[16])
{
    memcpy(c->decrypt_iv, peer_nonce, 16);
}

void mumble_crypt_encrypt(mumble_crypt_t *c, const uint8_t *plain, size_t len, uint8_t *dst)
{
    for (int i = 0; i < 16; i++) if (++c->encrypt_iv[i]) break;     // 128-bit increment
    uint8_t tag[16];
    aes128_begin(&c->aes);
    ocb_encrypt(c, plain, dst + 4, len, c->encrypt_iv, tag);
    aes128_end(&c->aes);
    dst[0] = c->encrypt_iv[0];
    dst[1] = tag[0]; dst[2] = tag[1]; dst[3] = tag[2];
}

bool mumble_crypt_decrypt(mumble_crypt_t *c, const uint8_t *src, size_t len, uint8_t *dst)
{
    if (len < 4) return false;
    uint8_t saveiv[16], ivbyte = src[0], tag[16];
    bool restore = false;
    int lost = 0, late = 0;
    memcpy(saveiv, c->decrypt_iv, 16);

    if (((c->decrypt_iv[0] + 1) & 0xff) == ivbyte) {
        // In order: increment, with carry if it wrapped.
        if (ivbyte > c->decrypt_iv[0]) c->decrypt_iv[0] = ivbyte;
        else if (ivbyte < c->decrypt_iv[0]) {
            c->decrypt_iv[0] = ivbyte;
            for (int i = 1; i < 16; i++) if (++c->decrypt_iv[i]) break;
        } else return false;
    } else {
        int diff = (int)ivbyte - (int)c->decrypt_iv[0];
        if (diff > 128) diff -= 256; else if (diff < -128) diff += 256;
        if (ivbyte < c->decrypt_iv[0] && diff > -30 && diff < 0) {
            late = 1; lost = -1; c->decrypt_iv[0] = ivbyte; restore = true;    // late, same wrap
        } else if (ivbyte > c->decrypt_iv[0] && diff > -30 && diff < 0) {
            late = 1; lost = -1; c->decrypt_iv[0] = ivbyte;                    // late, previous wrap
            for (int i = 1; i < 16; i++) if (c->decrypt_iv[i]--) break;
            restore = true;
        } else if (ivbyte > c->decrypt_iv[0] && diff > 0) {
            lost = ivbyte - c->decrypt_iv[0] - 1; c->decrypt_iv[0] = ivbyte;   // skipped ahead
        } else if (ivbyte < c->decrypt_iv[0] && diff > 0) {
            lost = 256 - c->decrypt_iv[0] + ivbyte - 1; c->decrypt_iv[0] = ivbyte;   // skipped past a wrap
            for (int i = 1; i < 16; i++) if (++c->decrypt_iv[i]) break;
        } else return false;
        if (c->decrypt_history[c->decrypt_iv[0]] == c->decrypt_iv[1]) {       // replay
            memcpy(c->decrypt_iv, saveiv, 16);
            return false;
        }
    }

    aes128_begin(&c->aes);
    bool ok = ocb_decrypt(c, src + 4, dst, len - 4, c->decrypt_iv, tag);
    aes128_end(&c->aes);
    if (!ok || memcmp(tag, src + 1, 3) != 0) {
        memcpy(c->decrypt_iv, saveiv, 16);
        return false;
    }
    c->decrypt_history[c->decrypt_iv[0]] = c->decrypt_iv[1];
    if (restore) memcpy(c->decrypt_iv, saveiv, 16);
    c->good++;
    c->late += (uint32_t)late;
    c->lost += (uint32_t)(lost > 0 ? lost : 0);
    return true;
}
