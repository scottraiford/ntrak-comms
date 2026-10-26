#include "station_udp_esp.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { int fd; } udp_t;

static void u_close(void *ctx) { udp_t *u = ctx; if (u->fd >= 0) { close(u->fd); u->fd = -1; } }

static int u_open(void *ctx, const char *host, uint16_t port)
{
    udp_t *u = ctx;
    u_close(u);
    char portstr[8];
    snprintf(portstr, sizeof portstr, "%u", port);
    struct addrinfo hints = { .ai_socktype = SOCK_DGRAM, .ai_family = AF_INET }, *res = NULL;
    if (getaddrinfo(host, portstr, &hints, &res) != 0 || !res) return -1;
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd >= 0 && connect(fd, res->ai_addr, res->ai_addrlen) != 0) { close(fd); fd = -1; }
    freeaddrinfo(res);
    if (fd < 0) return -1;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    u->fd = fd;
    return 0;
}

static int u_send(void *ctx, const void *buf, size_t len)
{
    udp_t *u = ctx;
    return send(u->fd, buf, len, 0) == (ssize_t)len ? 0 : -1;
}

static int u_recv(void *ctx, void *buf, size_t cap)
{
    udp_t *u = ctx;
    ssize_t n = recv(u->fd, buf, cap, 0);
    if (n > 0) return (int)n;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
    return n == 0 ? 0 : -1;
}

int station_udp_esp_fd(const mumble_udp_t *m) { return m ? ((const udp_t *)m->ctx)->fd : -1; }

mumble_udp_t *station_udp_esp_new(void)
{
    udp_t *u = calloc(1, sizeof *u);
    mumble_udp_t *m = calloc(1, sizeof *m);
    if (!u || !m) { free(u); free(m); return NULL; }
    u->fd = -1;
    m->ctx = u; m->open = u_open; m->send = u_send; m->recv = u_recv; m->close = u_close;
    return m;
}
