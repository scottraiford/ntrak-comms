#include "station_web_mac.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static station_web_io_t io;
static char index_path[1024], logo_path[1024];
static int listen_fd = -1;

static void send_all(int fd, const void *p, size_t n)
{
    const char *c = p;
    while (n) { ssize_t w = write(fd, c, n); if (w <= 0) return; c += w; n -= (size_t)w; }
}

static void respond(int fd, const char *status, const char *type, const void *body, size_t len)
{
    char head[256];
    int n = snprintf(head, sizeof head, "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n", status, type, len);
    send_all(fd, head, (size_t)n);
    if (body && len) send_all(fd, body, len);
}

static void respond_text(int fd, const char *status, const char *text) { respond(fd, status, "text/plain; charset=utf-8", text, strlen(text)); }

static void respond_json(int fd, char *text)
{
    if (!text) { respond_text(fd, "500 Internal Server Error", "out of memory"); return; }
    respond(fd, "200 OK", "application/json", text, strlen(text));
    free(text);
}

static void respond_file(int fd, const char *path, const char *type)
{
    FILE *f = fopen(path, "rb");
    if (!f) { respond_text(fd, "404 Not Found", "missing on this Mac"); return; }
    fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)len);
    if (buf && fread(buf, 1, (size_t)len, f) == (size_t)len) respond(fd, "200 OK", type, buf, (size_t)len);
    else respond_text(fd, "500 Internal Server Error", "read failed");
    free(buf);
    fclose(f);
}

static char *state_json(void)
{
    station_snapshot_t *s = malloc(sizeof *s);
    if (!s) return NULL;
    io.snapshot(io.ctx, s);
    char *t = station_web_state_json(s, &io);
    free(s);
    return t;
}

static char *config_json(void)
{
    station_snapshot_t *s = malloc(sizeof *s);
    if (!s) return NULL;
    io.snapshot(io.ctx, s);
    char *t = station_web_config_json(s);
    free(s);
    return t;
}

static void handle(int fd)
{
    char *req = malloc(65536);
    if (!req) { close(fd); return; }
    size_t got = 0;
    char *body = NULL;
    while (got < 65535) {                                // headers first
        ssize_t r = read(fd, req + got, 65535 - got);
        if (r <= 0) break;
        got += (size_t)r; req[got] = 0;
        if ((body = strstr(req, "\r\n\r\n")) != NULL) { body += 4; break; }
    }
    if (!body) { free(req); close(fd); return; }
    char method[8] = "", path[128] = "";
    sscanf(req, "%7s %127s", method, path);
    size_t clen = 0;
    const char *cl = strcasestr(req, "\r\nContent-Length:");
    if (cl) clen = (size_t)strtoul(cl + 17, NULL, 10);
    size_t have = got - (size_t)(body - req);
    char *full = NULL;                                   // the body, when it is a size worth keeping
    if (clen && clen <= 65536) {
        full = malloc(clen + 1);
        memcpy(full, body, have < clen ? have : clen);
        size_t n = have < clen ? have : clen;
        while (n < clen) { ssize_t r = read(fd, full + n, clen - n); if (r <= 0) break; n += (size_t)r; }
        full[clen] = 0;
    } else if (clen) {                                   // a firmware image: drain and discard
        size_t n = have;
        char sink[4096];
        while (n < clen) { ssize_t r = read(fd, sink, sizeof sink < clen - n ? sizeof sink : clen - n); if (r <= 0) break; n += (size_t)r; }
    }
    bool get = !strcmp(method, "GET"), post = !strcmp(method, "POST");
    if (get && (!strcmp(path, "/") || !strcmp(path, "/index.html"))) respond_file(fd, index_path, "text/html; charset=utf-8");
    else if (get && !strcmp(path, "/logo.jpg")) respond_file(fd, logo_path, "image/jpeg");
    else if (get && !strcmp(path, "/ota")) respond_file(fd, index_path, "text/html; charset=utf-8");   // the old upload address: same page
    else if (get && !strcmp(path, "/api/schema")) respond_json(fd, station_web_schema_json());
    else if (get && !strcmp(path, "/api/config")) respond_json(fd, config_json());
    else if (get && !strcmp(path, "/api/state")) respond_json(fd, state_json());
    else if (post && !strcmp(path, "/api/config")) {
        int applied = full ? station_web_apply_json(&io, full) : -1;
        if (applied == -1) respond_text(fd, "400 Bad Request", "not a JSON object");
        else if (applied == -2) respond_text(fd, "503 Service Unavailable", "the station did not take the save");
        else { io.sleep_ms(200); respond_json(fd, config_json()); }
    }
    else if (post && !strcmp(path, "/api/scan")) { station_web_scan(&io, 3000); respond_json(fd, state_json()); }
    else if (post && !strcmp(path, "/api/restart")) {
        respond_text(fd, "200 OK", "Restarting into normal operation. Saved settings apply now.");
        station_cmd_t cmd = { .kind = STATION_CMD_UPDATE_MODE, .arg = 0 };
        io.send(io.ctx, &cmd);
    }
    else if (post && !strcmp(path, "/ota")) {
        char msg[120];
        snprintf(msg, sizeof msg, "Received %zu bytes. The Mac app does not install station firmware; it is updated as an app.", clen);
        respond_text(fd, "200 OK", msg);
    }
    else respond_text(fd, "404 Not Found", "no such path");
    free(full);
    free(req);
    close(fd);
}

static void *serve(void *arg)
{
    (void)arg;
    for (;;) {
        int fd = accept(listen_fd, NULL, NULL);
        if (fd < 0) continue;
        handle(fd);
    }
    return NULL;
}

int station_web_mac_start(const station_web_io_t *wio, const char *index, const char *logo, uint16_t port)
{
    if (listen_fd >= 0) return 0;
    io = *wio;
    snprintf(index_path, sizeof index_path, "%s", index);
    snprintf(logo_path, sizeof logo_path, "%s", logo);
    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(listen_fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(listen_fd, 8) < 0) { perror("web"); close(listen_fd); listen_fd = -1; return -1; }
    pthread_t th;
    pthread_create(&th, NULL, serve, NULL);
    pthread_detach(th);
    fprintf(stderr, "remote configuration: http://localhost:%u/\n", port);
    return 0;
}
