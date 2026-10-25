#include "udp_posix.h"
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct { int fd; } udp_t;

static void u_close(void *ctx) { udp_t *u = ctx; if (u->fd >= 0) { close(u->fd); u->fd = -1; } }

static int u_open(void *ctx, const char *host, uint16_t port)
{
    udp_t *u = ctx;
    u_close(u);
    char portstr[8];
    snprintf(portstr, sizeof portstr, "%u", port);
    struct addrinfo hints = { .ai_socktype = SOCK_DGRAM }, *res = NULL;
    if (getaddrinfo(host, portstr, &hints, &res) != 0) return -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) { u->fd = fd; break; }   // fixes the peer; recv filters
        close(fd);
    }
    freeaddrinfo(res);
    if (u->fd < 0) return -1;
    fcntl(u->fd, F_SETFL, fcntl(u->fd, F_GETFL, 0) | O_NONBLOCK);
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

mumble_udp_t *udp_posix_new(void)
{
    udp_t *u = calloc(1, sizeof *u);
    mumble_udp_t *m = calloc(1, sizeof *m);
    if (!u || !m) { free(u); free(m); return NULL; }
    u->fd = -1;
    m->ctx = u; m->open = u_open; m->send = u_send; m->recv = u_recv; m->close = u_close;
    return m;
}

void udp_posix_free(mumble_udp_t *m) { if (!m) return; u_close(m->ctx); free(m->ctx); free(m); }
