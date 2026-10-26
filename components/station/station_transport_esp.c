#include "station_transport_esp.h"
#include "station_udp_esp.h"

#include "esp_log.h"
#include "esp_tls.h"
#include "lwip/sockets.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

#include <fcntl.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *TAG = "tls";

typedef struct {
    esp_tls_t *tls;
    int        fd;
    uint8_t    fp[32];
    bool       have_fp;
    int        wake_fd;            // eventfd; -1 none
    const mumble_udp_t *udp;       // its socket also ends the wait
} tr_t;

static void t_close(void *vctx)
{
    tr_t *t = vctx;
    if (t->tls) { esp_tls_conn_destroy(t->tls); t->tls = NULL; }
    t->fd = -1;
    t->have_fp = false;
}

static int t_connect(void *vctx, const char *host, uint16_t port)
{
    tr_t *t = vctx;
    t_close(t);
    // No CA: the server is self-signed and the client pins its fingerprint.
    esp_tls_cfg_t cfg = { .skip_common_name = true, .timeout_ms = 8000 };
    t->tls = esp_tls_init();
    if (!t->tls) return -1;
    if (esp_tls_conn_new_sync(host, (int)strlen(host), port, &cfg, t->tls) != 1) {
        ESP_LOGW(TAG, "TLS connect to %s:%u failed", host, port);
        t_close(t);
        return -1;
    }
    mbedtls_ssl_context *ssl = esp_tls_get_ssl_context(t->tls);
    const mbedtls_x509_crt *crt = ssl ? mbedtls_ssl_get_peer_cert(ssl) : NULL;
    if (crt && mbedtls_sha256(crt->raw.p, crt->raw.len, t->fp, 0) == 0) t->have_fp = true;
    if (esp_tls_get_conn_sockfd(t->tls, &t->fd) != ESP_OK) t->fd = -1;
    if (t->fd >= 0) fcntl(t->fd, F_SETFL, fcntl(t->fd, F_GETFL, 0) | O_NONBLOCK);
    return 0;
}

static int t_read(void *vctx, void *buf, size_t len, uint32_t timeout_ms)
{
    tr_t *t = vctx;
    if (!t->tls) return -1;
    if (esp_tls_get_bytes_avail(t->tls) <= 0 && t->fd >= 0) {
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(t->fd, &rf);
        int top = t->fd;
        int ufd = station_udp_esp_fd(t->udp);
        if (ufd >= 0) { FD_SET(ufd, &rf); if (ufd > top) top = ufd; }
        if (t->wake_fd >= 0) { FD_SET(t->wake_fd, &rf); if (t->wake_fd > top) top = t->wake_fd; }
        struct timeval tv = { .tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000 };
        int r = select(top + 1, &rf, NULL, NULL, &tv);
        if (r < 0) return -1;
        if (t->wake_fd >= 0 && FD_ISSET(t->wake_fd, &rf)) { uint64_t v; read(t->wake_fd, &v, sizeof v); }
        if (r == 0 || !FD_ISSET(t->fd, &rf)) return 0;      // timeout, a wake, or a datagram: nothing from TLS
    }
    ssize_t n = esp_tls_conn_read(t->tls, buf, len);
    if (n > 0) return (int)n;
    if (n == 0) return -1;                                   // closed
    if (n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE) return 0;
    return -1;
}

static int t_write(void *vctx, const void *buf, size_t len)
{
    tr_t *t = vctx;
    if (!t->tls) return -1;
    const uint8_t *p = buf;
    int spins = 0;
    while (len) {
        ssize_t n = esp_tls_conn_write(t->tls, p, len);
        if (n > 0) { p += n; len -= (size_t)n; spins = 0; continue; }
        if (n == ESP_TLS_ERR_SSL_WANT_WRITE || n == ESP_TLS_ERR_SSL_WANT_READ) {
            if (++spins > 200) return -1;                    // ~2 s of a wedged socket
            fd_set wf;
            FD_ZERO(&wf);
            FD_SET(t->fd, &wf);
            struct timeval tv = { .tv_sec = 0, .tv_usec = 10000 };
            select(t->fd + 1, NULL, &wf, NULL, &tv);
            continue;
        }
        return -1;
    }
    return 0;
}

static const uint8_t *t_fp(void *vctx)
{
    tr_t *t = vctx;
    return t->have_fp ? t->fp : NULL;
}

mumble_transport_t *station_transport_esp_new(void)
{
    tr_t *t = calloc(1, sizeof *t);
    mumble_transport_t *m = calloc(1, sizeof *m);
    if (!t || !m) { free(t); free(m); return NULL; }
    t->fd = -1;
    t->wake_fd = -1;
    m->ctx = t;
    m->connect = t_connect; m->read = t_read; m->write = t_write;
    m->close = t_close; m->peer_cert_sha256 = t_fp;
    return m;
}

void station_transport_esp_watch(mumble_transport_t *tr, int wake_fd, const mumble_udp_t *udp)
{
    tr_t *t = tr->ctx;
    t->wake_fd = wake_fd;
    t->udp = udp;
}
