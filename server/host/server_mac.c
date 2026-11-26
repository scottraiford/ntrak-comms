// The server on the Mac: the platform-free core behind OpenSSL and POSIX
// sockets, with the device's TLS settings (1.2, ECDHE-ECDSA-AES128-GCM-SHA256,
// a P-256 key), so a desktop Mumble client or the stations' host CLIs can be
// tried against exactly what the XIAO will offer. One thread, one select().
//
//   build-host/ntrak_server [--port N] [--max-users N] [--cert DIR] [-v]
//
// The key and certificate are made on first run and kept in DIR (build-host/
// by default), so the fingerprint stays the same between runs.

#include "server_core/server.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#define MAX_CONNS        64
#define HANDSHAKE_MS  10000

typedef struct {
    bool     used, up, closing;
    int      fd;
    SSL     *ssl;
    uint32_t t0;
    srv_addr_t peer;
} conn_t;

static conn_t conns[MAX_CONNS];
static srv_t *srv;
static int udp_fd = -1;
static int verbose;

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + (uint32_t)(ts.tv_nsec / 1000000));
}

static void logline(const char *tag, const char *fmt, ...)
{
    time_t t = time(NULL);
    char ts[16];
    strftime(ts, sizeof ts, "%H:%M:%S", localtime(&t));
    fprintf(stderr, "%s %-6s ", ts, tag);
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc('\n', stderr);
}

// ---------------------------------------------------------------- the core's ops

static int o_tcp_send(void *ctx, int id, const void *buf, size_t len)
{
    conn_t *c = &conns[id];
    if (!c->used || !c->up) return -1;
    const uint8_t *p = buf;
    while (len) {
        int w = SSL_write(c->ssl, p, (int)len);
        if (w > 0) { p += w; len -= (size_t)w; continue; }
        int e = SSL_get_error(c->ssl, w);
        if (e != SSL_ERROR_WANT_WRITE && e != SSL_ERROR_WANT_READ) return -1;
        fd_set wf; FD_ZERO(&wf); FD_SET(c->fd, &wf);
        struct timeval tv = { 1, 0 };
        if (select(c->fd + 1, NULL, &wf, NULL, &tv) <= 0) return -1;    // a client that stopped reading
    }
    return 0;
}

static void o_tcp_close(void *ctx, int id) { conns[id].closing = true; }

static int o_udp_send(void *ctx, const srv_addr_t *to, const void *buf, size_t len)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(to->port), .sin_addr.s_addr = htonl(to->ip) };
    return sendto(udp_fd, buf, len, 0, (struct sockaddr *)&a, sizeof a) < 0 ? -1 : 0;
}

static uint32_t o_now(void *ctx) { return now_ms(); }
static void o_random(void *ctx, void *buf, size_t len) { RAND_bytes(buf, (int)len); }
static void o_log(void *ctx, int level, const char *msg) { logline(level == 0 ? "ERROR" : level == 1 ? "warn" : "server", "%s", msg); }

static void o_event(void *ctx, const srv_event_t *ev)
{
    static const char *k[] = { "join", "leave", "move", "talk", "quiet" };
    if (ev->kind == SRV_EVT_LEAVE) logline(k[ev->kind], "%s (%s)", ev->name, ev->reason);
    else logline(k[ev->kind], "%s in %s", ev->name, ev->channel);
}

// ---------------------------------------------------------------- identity

static int make_identity(const char *key_path, const char *crt_path)
{
    EVP_PKEY *pk = EVP_EC_gen("P-256");
    X509 *x = X509_new();
    if (!pk || !x) return -1;
    X509_set_version(x, 2);
    uint8_t serial[8];
    RAND_bytes(serial, sizeof serial);
    serial[0] &= 0x7f;
    BIGNUM *bn = BN_bin2bn(serial, sizeof serial, NULL);
    BN_to_ASN1_INTEGER(bn, X509_get_serialNumber(x));
    BN_free(bn);
    X509_gmtime_adj(X509_getm_notBefore(x), 0);
    X509_gmtime_adj(X509_getm_notAfter(x), 25L * 365 * 24 * 3600);
    X509_set_pubkey(x, pk);
    X509_NAME *nm = X509_get_subject_name(x);
    X509_NAME_add_entry_by_txt(nm, "CN", MBSTRING_ASC, (const unsigned char *)"ntrak-server", -1, -1, 0);
    X509_set_issuer_name(x, nm);
    if (!X509_sign(x, pk, EVP_sha256())) return -1;
    FILE *f = fopen(key_path, "w");
    if (!f) return -1;
    PEM_write_PrivateKey(f, pk, NULL, NULL, 0, NULL, NULL);
    fclose(f);
    chmod(key_path, 0600);
    f = fopen(crt_path, "w");
    if (!f) return -1;
    PEM_write_X509(f, x);
    fclose(f);
    X509_free(x);
    EVP_PKEY_free(pk);
    return 0;
}

static uint8_t cert_sha256[32];

static SSL_CTX *tls_setup(const char *dir)
{
    char key[512], crt[512];
    snprintf(key, sizeof key, "%s/server-key.pem", dir);
    snprintf(crt, sizeof crt, "%s/server-cert.pem", dir);
    if (access(key, R_OK) || access(crt, R_OK)) {
        logline("tls", "no identity in %s: making a P-256 key and certificate", dir);
        mkdir(dir, 0755);
        if (make_identity(key, crt)) { logline("ERROR", "could not make the identity"); return NULL; }
    }
    SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_max_proto_version(ctx, TLS1_2_VERSION);           // as the device: TLS 1.2 only
    SSL_CTX_set_cipher_list(ctx, "ECDHE-ECDSA-AES128-GCM-SHA256");
    SSL_CTX_set1_groups_list(ctx, "P-256");
    SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_OFF);
    SSL_CTX_set_options(ctx, SSL_OP_NO_TICKET | SSL_OP_NO_RENEGOTIATION);
    if (SSL_CTX_use_certificate_file(ctx, crt, SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_use_PrivateKey_file(ctx, key, SSL_FILETYPE_PEM) != 1) {
        ERR_print_errors_fp(stderr);
        return NULL;
    }
    X509 *x = SSL_CTX_get0_certificate(ctx);
    unsigned char md[32]; unsigned int mdn = 0;
    X509_digest(x, EVP_sha256(), md, &mdn);
    char hex[65];
    memcpy(cert_sha256, md, sizeof cert_sha256);
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", md[i]);
    logline("tls", "certificate SHA-256 %s", hex);
    return ctx;
}

// ---------------------------------------------------------------- connections

static void conn_drop(int id)
{
    conn_t *c = &conns[id];
    if (c->up) srv_conn_closed(srv, id);
    SSL_free(c->ssl);
    close(c->fd);
    memset(c, 0, sizeof *c);
}

static void accept_one(int lfd, SSL_CTX *ctx)
{
    struct sockaddr_in a; socklen_t al = sizeof a;
    int fd = accept(lfd, (struct sockaddr *)&a, &al);
    if (fd < 0) return;
    int id = -1;
    for (int i = 0; i < MAX_CONNS && id < 0; i++) if (!conns[i].used) id = i;
    if (id < 0) { logline("warn", "connection table full"); close(fd); return; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    conn_t *c = &conns[id];
    *c = (conn_t){ .used = true, .fd = fd, .ssl = SSL_new(ctx), .t0 = now_ms(),
                   .peer = { .ip = ntohl(a.sin_addr.s_addr), .port = ntohs(a.sin_port) } };
    SSL_set_fd(c->ssl, fd);
    SSL_set_accept_state(c->ssl);
}

static void handshake(int id)
{
    conn_t *c = &conns[id];
    int r = SSL_do_handshake(c->ssl);
    if (r == 1) {
        c->up = true;
        char ip[INET_ADDRSTRLEN];
        struct in_addr ia = { htonl(c->peer.ip) };
        if (verbose) logline("tls", "%s:%u up (%s)", inet_ntop(AF_INET, &ia, ip, sizeof ip), c->peer.port, SSL_get_cipher(c->ssl));
        if (!srv_conn_open(srv, id, &c->peer)) { c->up = false; conn_drop(id); }
        return;
    }
    int e = SSL_get_error(c->ssl, r);
    if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) return;
    if (verbose) { logline("tls", "handshake failed"); ERR_print_errors_fp(stderr); }
    ERR_clear_error();
    conn_drop(id);
}

static void readable(int id)
{
    conn_t *c = &conns[id];
    uint8_t buf[4096];
    for (;;) {
        int r = SSL_read(c->ssl, buf, sizeof buf);
        if (r > 0) { srv_conn_data(srv, id, buf, (size_t)r); if (c->closing) return; continue; }
        int e = SSL_get_error(c->ssl, r);
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) return;
        ERR_clear_error();
        c->closing = true;
        return;
    }
}

static volatile sig_atomic_t stop;
static void on_signal(int sig) { (void)sig; stop = 1; }

int main(int argc, char **argv)
{
    int port = 64738;
    const char *dir = "build-host";
    srv_cfg_t cfg;
    srv_cfg_defaults(&cfg);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = 1;
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--max-users") && i + 1 < argc) cfg.max_users = (uint16_t)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--cert") && i + 1 < argc) dir = argv[++i];
        else { fprintf(stderr, "usage: ntrak_server [--port N] [--max-users N] [--cert DIR] [-v]\n"); return 2; }
    }
    cfg.os = "macOS";
    cfg.log_level = verbose ? 3 : 2;
    snprintf(cfg.welcome, sizeof cfg.welcome, "ntrak-server (Mac)");

    SSL_CTX *ctx = tls_setup(dir);
    if (!ctx) return 1;
    cfg.port = (uint16_t)port;
    memcpy(cfg.cert_sha256, cert_sha256, sizeof cfg.cert_sha256);   // discovery replies carry it
    srv_ops_t ops = { .tcp_send = o_tcp_send, .tcp_close = o_tcp_close, .udp_send = o_udp_send,
                      .now_ms = o_now, .random = o_random, .log = o_log, .event = o_event };
    srv = srv_create(&cfg, &ops);
    if (!srv) return 1;

    int lfd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(INADDR_ANY) };
    udp_fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (bind(lfd, (struct sockaddr *)&a, sizeof a) || listen(lfd, 8) || bind(udp_fd, (struct sockaddr *)&a, sizeof a)) {
        logline("ERROR", "cannot listen on %d: %s", port, strerror(errno));
        return 1;
    }
    fcntl(udp_fd, F_SETFL, fcntl(udp_fd, F_GETFL) | O_NONBLOCK);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);
    char path[64];
    logline("server", "listening on %d (TCP and UDP), %d channels:", port, srv_channel_count(srv));
    for (int i = 0; i < srv_channel_count(srv); i++) if (srv_channel_path(srv, (uint32_t)i, path, sizeof path)) logline("server", "  %d %s", i, path);

    uint32_t last_tick = now_ms();
    while (!stop) {
        fd_set rf; FD_ZERO(&rf);
        FD_SET(lfd, &rf); FD_SET(udp_fd, &rf);
        int maxfd = lfd > udp_fd ? lfd : udp_fd;
        for (int i = 0; i < MAX_CONNS; i++) if (conns[i].used) { FD_SET(conns[i].fd, &rf); if (conns[i].fd > maxfd) maxfd = conns[i].fd; }
        struct timeval tv = { 0, 200000 };
        int n = select(maxfd + 1, &rf, NULL, NULL, &tv);
        if (n < 0 && errno != EINTR) break;
        if (n > 0) {
            if (FD_ISSET(udp_fd, &rf)) {
                uint8_t d[1500]; struct sockaddr_in from; socklen_t fl = sizeof from;
                ssize_t k;
                while ((k = recvfrom(udp_fd, d, sizeof d, 0, (struct sockaddr *)&from, &fl)) > 0) {
                    srv_addr_t sa = { .ip = ntohl(from.sin_addr.s_addr), .port = ntohs(from.sin_port) };
                    srv_udp(srv, &sa, d, (size_t)k);
                    fl = sizeof from;
                }
            }
            for (int i = 0; i < MAX_CONNS; i++) {
                if (!conns[i].used || !FD_ISSET(conns[i].fd, &rf)) continue;
                if (conns[i].up) readable(i); else handshake(i);
            }
            if (FD_ISSET(lfd, &rf)) accept_one(lfd, ctx);
        }
        uint32_t t = now_ms();
        for (int i = 0; i < MAX_CONNS; i++) {
            conn_t *c = &conns[i];
            if (c->used && !c->up && t - c->t0 > HANDSHAKE_MS) conn_drop(i);
            else if (c->used && c->closing) conn_drop(i);
        }
        if (t - last_tick >= 1000) { last_tick = t; srv_tick(srv); }
    }
    logline("server", "stopping");
    for (int i = 0; i < MAX_CONNS; i++) if (conns[i].used) conn_drop(i);
    srv_destroy(srv);
    SSL_CTX_free(ctx);
    return 0;
}
