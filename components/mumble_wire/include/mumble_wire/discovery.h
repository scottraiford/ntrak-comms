#pragma once

// How a station finds the server (docs/server.md, "Discovery"): a station with
// no server address broadcasts a probe to UDP port 64738, and the server, whose
// voice socket is already there, answers to the sender. The reply names the
// server, its Mumble port and its certificate's SHA-256, so a station that has
// pinned a certificate accepts only that server. Not part of Mumble: the
// magic keeps it apart from Mumble's own 12-byte ping on the same port.
//
//   probe  "NTRK?" ver(1) nonce(4)                                     10 bytes
//   reply  "NTRK!" ver(1) nonce(4) port(2) users(2) max_users(2)
//          sha256(32) name_len(1) name                                 <= 80 bytes
//
// Integers big-endian; the nonce is echoed so a station can match its replies.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NTRK_DISCOVERY_PORT     64738
#define NTRK_DISCOVERY_VERSION  1
#define NTRK_PROBE_LEN          10
#define NTRK_REPLY_MAX          80
#define NTRK_NAME_MAX           32      // with its NUL

typedef struct {
    uint32_t nonce;
    uint16_t port, users, max_users;
    uint8_t  sha256[32];
    char     name[NTRK_NAME_MAX];
} ntrk_reply_t;

size_t ntrk_probe_encode(uint8_t *b, size_t cap, uint32_t nonce);          // 0 if cap is too small
bool   ntrk_probe_decode(const uint8_t *p, size_t n, uint32_t *nonce);
size_t ntrk_reply_encode(uint8_t *b, size_t cap, const ntrk_reply_t *r);   // 0 if cap is too small
bool   ntrk_reply_decode(const uint8_t *p, size_t n, ntrk_reply_t *r);

// "ab12..." (64 hex digits, either case) to bytes; false if it is not one.
bool   ntrk_hex_sha256(const char *hex, uint8_t out[32]);
