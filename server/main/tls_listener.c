#include "tls_listener.h"

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <unistd.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"

static const char *TAG = "tls";

// The array's bound, not the client limit: free heap is the limit, and lwIP's
// socket count (CONFIG_LWIP_MAX_SOCKETS) the backstop.
#define MAX_CONNS 64

typedef struct {
    mbedtls_net_context net;
    mbedtls_ssl_context ssl;
    bool     up;
    int64_t  t0;
    size_t   free_before;       // heap before accept, for the per-client cost
} conn_t;

static mbedtls_ssl_config conf;
static conn_t *conns[MAX_CONNS];
static tls_listener_stats_t st;
static const int suites[] = { MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256, 0 };
static const uint16_t groups[] = { MBEDTLS_SSL_IANA_TLS_GROUP_SECP256R1, MBEDTLS_SSL_IANA_TLS_GROUP_NONE };

static size_t heap_free(void) { return heap_caps_get_free_size(MALLOC_CAP_8BIT); }

void tls_listener_stats(tls_listener_stats_t *out) { *out = st; }

static void conn_close(int i, const char *why)
{
    conn_t *c = conns[i];
    if (c->up) st.clients--; else st.handshaking--;
    mbedtls_ssl_free(&c->ssl);
    mbedtls_net_free(&c->net);
    free(c);
    conns[i] = NULL;
    st.closed++;
    ESP_LOGI(TAG, "closed (%s): %d clients, heap free %u", why, st.clients, (unsigned)heap_free());
}

static void handshake_step(int i)
{
    conn_t *c = conns[i];
    int r = mbedtls_ssl_handshake(&c->ssl);
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return;
    if (r) {
        st.failed++;
        ESP_LOGW(TAG, "handshake failed: -0x%04x", -r);
        conn_close(i, "handshake");
        return;
    }
    c->up = true;
    st.handshaking--;
    st.clients++;
    st.handshake_ms_last = (uint32_t)((esp_timer_get_time() - c->t0) / 1000);
    if (st.handshake_ms_last > st.handshake_ms_max) st.handshake_ms_max = st.handshake_ms_last;
    size_t f = heap_free();
    ESP_LOGI(TAG, "client %d up in %lu ms: heap free %u (this client %d B), min %u, largest block %u",
             st.clients, (unsigned long)st.handshake_ms_last, (unsigned)f, (int)(c->free_before - f),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}

static void client_read(int i)
{
    conn_t *c = conns[i];
    unsigned char buf[256];
    for (;;) {
        int r = mbedtls_ssl_read(&c->ssl, buf, sizeof buf);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return;
        if (r <= 0) { conn_close(i, r == 0 || r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY ? "peer" : "read"); return; }
        int w = mbedtls_ssl_write(&c->ssl, buf, (size_t)r);     // echo: exercises the send buffer too
        if (w < 0 && w != MBEDTLS_ERR_SSL_WANT_WRITE) { conn_close(i, "write"); return; }
    }
}

static void accept_one(int lfd)
{
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    size_t before = heap_free();
    int fd = accept(lfd, (struct sockaddr *)&a, &al);
    if (fd < 0) return;
    int slot = -1;
    for (int i = 0; i < MAX_CONNS && slot < 0; i++) if (!conns[i]) slot = i;
    if (before < TLS_HEAP_RESERVE || slot < 0) {
        st.refused++;
        ESP_LOGW(TAG, "refused a client: heap free %u (reserve %u), %d clients", (unsigned)before, TLS_HEAP_RESERVE, st.clients);
        close(fd);
        return;
    }
    conn_t *c = calloc(1, sizeof *c);
    if (!c) { st.refused++; close(fd); return; }
    c->net.fd = fd;
    c->t0 = esp_timer_get_time();
    c->free_before = before;
    mbedtls_net_set_nonblock(&c->net);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    mbedtls_ssl_init(&c->ssl);
    int r = mbedtls_ssl_setup(&c->ssl, &conf);
    if (r) {
        ESP_LOGW(TAG, "ssl_setup: -0x%04x", -r);
        mbedtls_ssl_free(&c->ssl);
        close(fd);
        free(c);
        st.refused++;
        return;
    }
    mbedtls_ssl_set_bio(&c->ssl, &c->net, mbedtls_net_send, mbedtls_net_recv, NULL);
    conns[slot] = c;
    st.accepted++;
    st.handshaking++;
    handshake_step(slot);
}

static void listener_task(void *arg)
{
    (void)arg;
    int lfd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(TLS_PORT), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (lfd < 0 || bind(lfd, (struct sockaddr *)&a, sizeof a) || listen(lfd, 4)) {
        ESP_LOGE(TAG, "cannot listen on %d: errno %d", TLS_PORT, errno);
        vTaskDelete(NULL);
    }
    ESP_LOGI(TAG, "listening on %d, heap free %u", TLS_PORT, (unsigned)heap_free());

    for (;;) {
        fd_set rf;
        FD_ZERO(&rf);
        int maxfd = -1;
        if (st.handshaking == 0) { FD_SET(lfd, &rf); maxfd = lfd; }      // one handshake at a time
        int64_t now = esp_timer_get_time();
        for (int i = 0; i < MAX_CONNS; i++) {
            conn_t *c = conns[i];
            if (!c) continue;
            if (!c->up && now - c->t0 > (int64_t)TLS_HANDSHAKE_MS * 1000) { st.failed++; conn_close(i, "handshake timeout"); continue; }
            FD_SET(c->net.fd, &rf);
            if (c->net.fd > maxfd) maxfd = c->net.fd;
        }
        struct timeval tv = { .tv_sec = 0, .tv_usec = 250 * 1000 };
        int n = select(maxfd + 1, &rf, NULL, NULL, &tv);
        if (n <= 0) continue;
        for (int i = 0; i < MAX_CONNS; i++) {
            if (!conns[i] || !FD_ISSET(conns[i]->net.fd, &rf)) continue;
            if (conns[i]->up) client_read(i); else handshake_step(i);
        }
        if (FD_ISSET(lfd, &rf)) accept_one(lfd);
    }
}

esp_err_t tls_listener_start(const tls_identity_t *id)
{
    mbedtls_ssl_config_init(&conf);
    int r = mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (r) { ESP_LOGE(TAG, "config: -0x%04x", -r); return ESP_FAIL; }
    mbedtls_ssl_conf_rng(&conf, tls_identity_rng, NULL);
    mbedtls_ssl_conf_min_tls_version(&conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_ciphersuites(&conf, suites);
    mbedtls_ssl_conf_groups(&conf, groups);
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_NONE);     // no client certificates
    r = mbedtls_ssl_conf_own_cert(&conf, (mbedtls_x509_crt *)&id->crt, (mbedtls_pk_context *)&id->key);
    if (r) { ESP_LOGE(TAG, "own_cert: -0x%04x", -r); return ESP_FAIL; }
    return xTaskCreate(listener_task, "tls", TLS_TASK_STACK, NULL, 5, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
