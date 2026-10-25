#include "transport_openssl.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

typedef struct {
    SSL_CTX *ctx;
    SSL     *ssl;
    int      fd;
    uint8_t  fp[32];
    bool     have_fp;
} ossl_t;

static void o_close(void *vctx)
{
    ossl_t *o = vctx;
    if (o->ssl) { SSL_shutdown(o->ssl); SSL_free(o->ssl); o->ssl = NULL; }
    if (o->ctx) { SSL_CTX_free(o->ctx); o->ctx = NULL; }
    if (o->fd >= 0) { close(o->fd); o->fd = -1; }
    o->have_fp = false;
}

static int o_connect(void *vctx, const char *host, uint16_t port)
{
    ossl_t *o = vctx;
    o_close(o);

    char portstr[8];
    snprintf(portstr, sizeof portstr, "%u", port);
    struct addrinfo hints = { .ai_socktype = SOCK_STREAM }, *res = NULL;
    if (getaddrinfo(host, portstr, &hints, &res) != 0) return -1;
    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        close(fd); fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) return -1;

    o->ctx = SSL_CTX_new(TLS_client_method());
    SSL_CTX_set_verify(o->ctx, SSL_VERIFY_NONE, NULL);   // pinning happens in the client
    o->ssl = SSL_new(o->ctx);
    SSL_set_fd(o->ssl, fd);
    o->fd = fd;
    if (SSL_connect(o->ssl) != 1) {
        ERR_print_errors_fp(stderr);
        o_close(o);
        return -1;
    }
    X509 *cert = SSL_get1_peer_certificate(o->ssl);
    if (cert) {
        unsigned int n = 0;
        if (X509_digest(cert, EVP_sha256(), o->fp, &n) == 1 && n == 32) o->have_fp = true;
        X509_free(cert);
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    return 0;
}

static int o_read(void *vctx, void *buf, size_t len, uint32_t timeout_ms)
{
    ossl_t *o = vctx;
    if (!o->ssl) return -1;
    if (SSL_pending(o->ssl) == 0) {
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(o->fd, &rf);
        struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
        int r = select(o->fd + 1, &rf, NULL, NULL, &tv);
        if (r == 0) return 0;
        if (r < 0) return errno == EINTR ? 0 : -1;
    }
    int n = SSL_read(o->ssl, buf, (int)len);
    if (n > 0) return n;
    int e = SSL_get_error(o->ssl, n);
    if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) return 0;
    return -1;
}

static int o_write(void *vctx, const void *buf, size_t len)
{
    ossl_t *o = vctx;
    if (!o->ssl) return -1;
    const uint8_t *p = buf;
    while (len) {
        int n = SSL_write(o->ssl, p, (int)len);
        if (n > 0) { p += n; len -= (size_t)n; continue; }
        int e = SSL_get_error(o->ssl, n);
        if (e == SSL_ERROR_WANT_WRITE || e == SSL_ERROR_WANT_READ) {
            fd_set wf;
            FD_ZERO(&wf);
            FD_SET(o->fd, &wf);
            struct timeval tv = { 1, 0 };
            select(o->fd + 1, NULL, &wf, NULL, &tv);
            continue;
        }
        return -1;
    }
    return 0;
}

static const uint8_t *o_fp(void *vctx)
{
    ossl_t *o = vctx;
    return o->have_fp ? o->fp : NULL;
}

mumble_transport_t *transport_openssl_new(void)
{
    ossl_t *o = calloc(1, sizeof *o);
    mumble_transport_t *t = calloc(1, sizeof *t);
    if (!o || !t) { free(o); free(t); return NULL; }
    o->fd = -1;
    t->ctx = o;
    t->connect = o_connect; t->read = o_read; t->write = o_write;
    t->close = o_close; t->peer_cert_sha256 = o_fp;
    return t;
}

void transport_openssl_free(mumble_transport_t *t)
{
    if (!t) return;
    o_close(t->ctx);
    free(t->ctx);
    free(t);
}
