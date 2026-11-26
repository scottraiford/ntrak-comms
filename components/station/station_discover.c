#include "station/station_discover.h"
#include "mumble_wire/discovery.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static uint32_t ms_now(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint32_t)(tv.tv_sec * 1000u + (uint32_t)(tv.tv_usec / 1000));
}

static void hex32(const uint8_t *b, char *out)
{
    static const char d[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) { out[2 * i] = d[b[i] >> 4]; out[2 * i + 1] = d[b[i] & 15]; }
    out[64] = 0;
}

int station_discover(void *ctx, const char *pin_hex, station_server_t *out, int max)
{
    (void)ctx;
    uint8_t pin[32];
    bool pinned = pin_hex && pin_hex[0] && ntrk_hex_sha256(pin_hex, pin);
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return 0;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    struct sockaddr_in any = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(fd, (struct sockaddr *)&any, sizeof any)) { close(fd); return 0; }

    // The nonce only matches replies to this probe; it guards against nothing.
    uint32_t t0 = ms_now(), nonce = t0 ^ (uint32_t)time(NULL) * 2654435761u;
    uint8_t probe[NTRK_PROBE_LEN];
    ntrk_probe_encode(probe, sizeof probe, nonce);
    struct sockaddr_in bcast = { .sin_family = AF_INET, .sin_port = htons(NTRK_DISCOVERY_PORT),
                                 .sin_addr.s_addr = htonl(INADDR_BROADCAST) };
    int n = 0, sent = 0;
    bool done = false;
    while (!done) {
        uint32_t elapsed = ms_now() - t0;
        if (elapsed >= STATION_DISCOVER_MS) break;
        if (sent < 3 && elapsed >= (uint32_t)sent * (STATION_DISCOVER_MS / 3)) {
            sendto(fd, probe, sizeof probe, 0, (struct sockaddr *)&bcast, sizeof bcast);
            sent++;
        }
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(fd, &rf);
        struct timeval tv = { 0, 100 * 1000 };
        if (select(fd + 1, &rf, NULL, NULL, &tv) <= 0) continue;
        uint8_t b[NTRK_REPLY_MAX + 16];
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int len = (int)recvfrom(fd, b, sizeof b, 0, (struct sockaddr *)&from, &fl);
        ntrk_reply_t r;
        if (len <= 0 || !ntrk_reply_decode(b, (size_t)len, &r) || r.nonce != nonce) continue;
        station_server_t e = { .port = r.port, .users = r.users, .max_users = r.max_users };
        inet_ntop(AF_INET, &from.sin_addr, e.host, sizeof e.host);
        snprintf(e.name, sizeof e.name, "%s", r.name);
        hex32(r.sha256, e.cert_fp);
        bool seen = false;                                            // each probe is answered again
        for (int k = 0; k < n && !seen; k++) seen = !strcmp(out[k].cert_fp, e.cert_fp) && !strcmp(out[k].host, e.host);
        bool ours = pinned && !memcmp(r.sha256, pin, 32);
        if (!seen && n < max) out[n++] = e;
        else if (!seen && ours && max > 0) out[max - 1] = e;          // a full list still gets the one we want
        if (ours) done = true;                                        // no need to wait for the rest
    }
    close(fd);
    return n;
}
