#include "control.h"
#include "logsink.h"
#include "voice.h"
#if BOARD_SPEAKER
#include "speaker.h"
#endif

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
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/error.h"
#include "mbedtls/ssl.h"
#include "server_core/srv_syslog.h"

static const char *TAG = "control";

typedef struct {
    mbedtls_net_context net;
    mbedtls_ssl_context ssl;
    bool       up, closing;
    int64_t    t0;
    size_t     free_before;
    srv_addr_t peer;
} conn_t;

static mbedtls_ssl_config conf;
static conn_t *conns[CONTROL_MAX_CONNS];
static control_stats_t st;
static srv_t *srv;
static SemaphoreHandle_t lock;
static const int suites[] = { MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256, 0 };
static const uint16_t groups[] = { MBEDTLS_SSL_IANA_TLS_GROUP_SECP256R1, MBEDTLS_SSL_IANA_TLS_GROUP_NONE };

static size_t heap_free(void) { return heap_caps_get_free_size(MALLOC_CAP_8BIT); }

// Writes are coalesced: consecutive sends to the same connection gather here
// and go out as one TLS record when the core writes to another connection or
// the lock is released. A newcomer's sync (~55 messages) becomes one record
// instead of 55, each of which lwIP would hold in an MSS-sized pbuf until
// acknowledged (sdkconfig.defaults). One buffer, not one per connection: a
// broadcast touches every connection once, and gains nothing from more.
static uint8_t pend[CONFIG_MBEDTLS_SSL_OUT_CONTENT_LEN];
static size_t  pend_len;
static int     pend_id = -1;
static void    flush_pending(void);

srv_t *control_core(void) { return srv; }
void core_lock(void)   { xSemaphoreTake(lock, portMAX_DELAY); }
void core_unlock(void) { flush_pending(); xSemaphoreGive(lock); }

void control_stats(control_stats_t *out)
{
    core_lock();
    *out = st;
    out->users = srv ? srv_user_count(srv) : 0;
    core_unlock();
}

// ---------------------------------------------------------------- the core's ops (lock held)

static int ssl_write_all(conn_t *c, const unsigned char *p, size_t len)
{
    int64_t t0 = esp_timer_get_time();
    while (len) {
        int w = mbedtls_ssl_write(&c->ssl, p, len);
        if (w > 0) { p += w; len -= (size_t)w; continue; }
        if (w != MBEDTLS_ERR_SSL_WANT_WRITE && w != MBEDTLS_ERR_SSL_WANT_READ) return -1;
        // lwIP's send buffer is full: the client is not reading. Wait briefly
        // (the lock is held, so voice waits too), then give up on it.
        if (esp_timer_get_time() - t0 > CONTROL_SEND_WAIT_MS * 1000) return -1;
        vTaskDelay(1);
    }
    return 0;
}

static void flush_pending(void)
{
    if (pend_id < 0 || !pend_len) { pend_id = -1; pend_len = 0; return; }
    conn_t *c = conns[pend_id];
    if (c && c->up && !c->closing && ssl_write_all(c, pend, pend_len) < 0) {
        ESP_LOGD(TAG, "connection %d: write failed", pend_id);
        c->closing = true;                          // the core hears of it through srv_conn_closed
    }
    pend_id = -1;
    pend_len = 0;
}

static int o_tcp_send(void *ctx, int id, const void *buf, size_t len)
{
    conn_t *c = (id >= 0 && id < CONTROL_MAX_CONNS) ? conns[id] : NULL;
    if (!c || !c->up || c->closing) return -1;
    if (pend_id != id || pend_len + len > sizeof pend) flush_pending();
    if (len > sizeof pend) return ssl_write_all(c, buf, len);
    if (c->closing) return -1;
    pend_id = id;
    memcpy(pend + pend_len, buf, len);
    pend_len += len;
    return 0;
}

static void o_tcp_close(void *ctx, int id)
{
    if (id >= 0 && id < CONTROL_MAX_CONNS && conns[id]) conns[id]->closing = true;
}

static int o_udp_send(void *ctx, const srv_addr_t *to, const void *buf, size_t len) { return voice_send(to, buf, len); }
static uint32_t o_now(void *ctx) { return (uint32_t)(esp_timer_get_time() / 1000); }
static void o_random(void *ctx, void *buf, size_t len) { esp_fill_random(buf, len); }

static void o_log(void *ctx, int level, const char *msg)
{
    switch (level) {
    case 0:  ESP_LOGE("core", "%s", msg); break;
    case 1:  ESP_LOGW("core", "%s", msg); break;
    case 2:  ESP_LOGI("core", "%s", msg); break;
    default: ESP_LOGD("core", "%s", msg); break;
    }
}

static void o_event(void *ctx, const srv_event_t *ev)
{
    static const char *k[] = { "join", "leave", "move", "talk", "quiet" };
    if (ev->kind == SRV_EVT_LEAVE) ESP_LOGI("event", "%s %s (%s)", k[ev->kind], ev->name, ev->reason);
    else ESP_LOGI("event", "%s %s in %s", k[ev->kind], ev->name, ev->channel);
    logsink_event(ev);
}

#if BOARD_SPEAKER
static void o_monitor(void *ctx, uint32_t session, int64_t seq, const uint8_t *opus, size_t len, bool last)
{
    speaker_voice(session, seq, opus, len, last);
}
#endif

// ---------------------------------------------------------------- connections

// Lock held when the connection is up: the core may still be writing to it.
static void conn_free(int i, const char *why)
{
    conn_t *c = conns[i];
    if (pend_id == i) { pend_id = -1; pend_len = 0; }   // nobody left to send it to
    if (c->up) { srv_conn_closed(srv, i); st.conns--; }
    else st.handshaking--;
    mbedtls_ssl_free(&c->ssl);
    mbedtls_net_free(&c->net);
    free(c);
    conns[i] = NULL;
    st.closed++;
    ESP_LOGD(TAG, "closed (%s): %d connections, heap free %u", why, st.conns, (unsigned)heap_free());
}

// A handshake that failed or timed out, on the console and so in the event log
// and syslog (MSGID tls): the client's address and why, so a client that cannot connect can be
// diagnosed from the page. `err` is mbedTLS's code, 0 for a timeout.
static void handshake_failed(const conn_t *c, int err)
{
    char ip[16], why[96], m[200];
    snprintf(ip, sizeof ip, "%u.%u.%u.%u", (unsigned)(c->peer.ip >> 24), (unsigned)(c->peer.ip >> 16 & 255),
             (unsigned)(c->peer.ip >> 8 & 255), (unsigned)(c->peer.ip & 255));
    if (err) mbedtls_strerror(err, why, sizeof why);
    else snprintf(why, sizeof why, "no handshake within %d s", CONTROL_HANDSHAKE_MS / 1000);
    size_t k = srv_syslog_kv(m, sizeof m, 0, "event", "handshake_failed");
    k = srv_syslog_kv(m, sizeof m, k, "ip", ip);
    if (err) {
        char code[12];
        snprintf(code, sizeof code, "-0x%04x", -err);
        k = srv_syslog_kv(m, sizeof m, k, "error", code);
    }
    srv_syslog_kv(m, sizeof m, k, "reason", why);
    ESP_LOGW("tls", "%s", m);                       // to the log as MSGID tls (logsink.h)
}

// Not under the lock: the core does not know this connection yet.
static void handshake_step(int i)
{
    conn_t *c = conns[i];
    int r = mbedtls_ssl_handshake(&c->ssl);
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return;
    if (r) {
        st.failed++;
        handshake_failed(c, r);
        core_lock(); conn_free(i, "handshake"); core_unlock();
        return;
    }
    st.handshake_ms_last = (uint32_t)((esp_timer_get_time() - c->t0) / 1000);
    if (st.handshake_ms_last > st.handshake_ms_max) st.handshake_ms_max = st.handshake_ms_last;
    core_lock();
    st.handshaking--;
    c->up = true;
    st.conns++;
    if (!srv_conn_open(srv, i, &c->peer)) { c->closing = true; }
    core_unlock();
    ESP_LOGD(TAG, "connection %d up in %lu ms, heap free %u (it cost %d B)", st.conns,
             (unsigned long)st.handshake_ms_last, (unsigned)heap_free(), (int)(c->free_before - heap_free()));
}

// Lock held. Reads until mbedTLS wants the socket again: stopping early could
// leave decrypted bytes inside mbedTLS that select() would never report.
static void read_ready(int i)
{
    conn_t *c = conns[i];
    unsigned char buf[1024];
    while (!c->closing) {
        int r = mbedtls_ssl_read(&c->ssl, buf, sizeof buf);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return;
        if (r <= 0) { c->closing = true; return; }
        srv_conn_data(srv, i, buf, (size_t)r);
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
    for (int i = 0; i < CONTROL_MAX_CONNS && slot < 0; i++) if (!conns[i]) slot = i;
    if (before < CONTROL_HEAP_RESERVE || slot < 0) {
        st.refused++;
        ESP_LOGW(TAG, "refused a client: heap free %u (reserve %u), %d connections (limit %d)",
                 (unsigned)before, CONTROL_HEAP_RESERVE, st.conns, CONTROL_MAX_CONNS);
        close(fd);
        return;
    }
    conn_t *c = calloc(1, sizeof *c);
    if (!c) { st.refused++; close(fd); return; }
    c->net.fd = fd;
    c->t0 = esp_timer_get_time();
    c->free_before = before;
    c->peer = (srv_addr_t){ .ip = ntohl(a.sin_addr.s_addr), .port = ntohs(a.sin_port) };
    mbedtls_net_set_nonblock(&c->net);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    mbedtls_ssl_init(&c->ssl);
    if (mbedtls_ssl_setup(&c->ssl, &conf)) {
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

static void control_task(void *arg)
{
    (void)arg;
    int lfd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(CONTROL_PORT), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (lfd < 0 || bind(lfd, (struct sockaddr *)&a, sizeof a) || listen(lfd, 4)) {
        ESP_LOGE(TAG, "cannot listen on %d: errno %d", CONTROL_PORT, errno);
        vTaskDelete(NULL);
    }
    ESP_LOGI(TAG, "listening on %d, up to %d connections, heap free %u", CONTROL_PORT, CONTROL_MAX_CONNS, (unsigned)heap_free());

    int64_t last_tick = esp_timer_get_time();
    for (;;) {
        fd_set rf;
        FD_ZERO(&rf);
        int maxfd = -1;
        if (st.handshaking == 0) { FD_SET(lfd, &rf); maxfd = lfd; }      // one handshake at a time
        for (int i = 0; i < CONTROL_MAX_CONNS; i++) {
            conn_t *c = conns[i];
            if (!c || c->closing) continue;
            FD_SET(c->net.fd, &rf);
            if (c->net.fd > maxfd) maxfd = c->net.fd;
        }
        struct timeval tv = { .tv_sec = 0, .tv_usec = 200 * 1000 };
        int n = select(maxfd + 1, &rf, NULL, NULL, &tv);
        if (n > 0) {
            for (int i = 0; i < CONTROL_MAX_CONNS; i++) {
                conn_t *c = conns[i];
                if (!c || c->closing || !FD_ISSET(c->net.fd, &rf)) continue;
                if (!c->up) { handshake_step(i); continue; }
                core_lock();
                read_ready(i);
                core_unlock();
            }
            if (FD_ISSET(lfd, &rf)) accept_one(lfd);
        }
        int64_t now = esp_timer_get_time();
        core_lock();
        for (int i = 0; i < CONTROL_MAX_CONNS; i++) {
            conn_t *c = conns[i];
            if (!c) continue;
            if (c->closing) conn_free(i, "closed");
            else if (!c->up && now - c->t0 > (int64_t)CONTROL_HANDSHAKE_MS * 1000) { st.failed++; handshake_failed(c, 0); conn_free(i, "handshake timeout"); }
        }
        if (now - last_tick >= 1000 * 1000) { last_tick = now; srv_tick(srv); }
        core_unlock();
    }
}

esp_err_t control_start(const tls_identity_t *id, const srv_cfg_t *cfg)
{
    lock = xSemaphoreCreateMutex();
    if (!lock) return ESP_ERR_NO_MEM;
    srv_ops_t ops = { .tcp_send = o_tcp_send, .tcp_close = o_tcp_close, .udp_send = o_udp_send,
                      .now_ms = o_now, .random = o_random, .log = o_log, .event = o_event,
#if BOARD_SPEAKER
                      .monitor = o_monitor,
#endif
    };
    srv = srv_create(cfg, &ops);
    if (!srv) return ESP_ERR_NO_MEM;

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

    if (voice_start(CONTROL_PORT) != ESP_OK) return ESP_FAIL;
    return xTaskCreate(control_task, "control", CONTROL_TASK_STACK, NULL, CONTROL_TASK_PRIO, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
