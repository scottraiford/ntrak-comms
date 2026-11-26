#include "web.h"

#include <stdio.h>
#include <stdlib.h>
#include "control.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "net.h"

static const char *TAG = "web";
static const tls_identity_t *ident;

static esp_err_t get_heap(httpd_req_t *req)
{
    control_stats_t s;
    control_stats(&s);
    char buf[400];
    int n = snprintf(buf, sizeof buf,
        "{\"free\":%u,\"min_free\":%u,\"largest\":%u,\"clients\":%d,\"users\":%d,\"handshaking\":%d,"
        "\"accepted\":%lu,\"refused\":%lu,\"failed\":%lu,\"closed\":%lu,"
        "\"handshake_ms_last\":%lu,\"handshake_ms_max\":%lu,\"uptime_s\":%lu}",
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
        s.conns, s.users, s.handshaking, (unsigned long)s.accepted, (unsigned long)s.refused,
        (unsigned long)s.failed, (unsigned long)s.closed,
        (unsigned long)s.handshake_ms_last, (unsigned long)s.handshake_ms_max,
        (unsigned long)(esp_timer_get_time() / 1000000));
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, n);
}

// JSON string body: quotes, backslashes and control characters escaped.
static void json_str(char *out, size_t cap, const char *s)
{
    size_t o = 0;
    for (; *s && o + 7 < cap; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = (char)c; }
        else if (c < 0x20) o += (size_t)snprintf(out + o, cap - o, "\\u%04x", c);
        else out[o++] = (char)c;
    }
    out[o] = 0;
}

// The users on the server now: name, channel, voice path, talking, idle time.
static esp_err_t get_status(httpd_req_t *req)
{
    int cap = CONTROL_MAX_CONNS;
    srv_user_info_t *u = malloc((size_t)cap * sizeof *u);
    if (!u) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    core_lock();
    int n = srv_users(control_core(), u, cap);
    core_unlock();
    httpd_resp_set_type(req, "application/json");
    char line[1024], name[SRV_NAME_MAX * 6], chan[2 * SRV_NAME_MAX * 6];    // escaping can grow a byte to six
    snprintf(line, sizeof line, "{\"ip\":\"%s\",\"uptime_s\":%lu,\"free\":%u,\"users\":[",
             net_ip(), (unsigned long)(esp_timer_get_time() / 1000000), (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
    httpd_resp_sendstr_chunk(req, line);
    for (int i = 0; i < n; i++) {
        json_str(name, sizeof name, u[i].name);
        json_str(chan, sizeof chan, u[i].channel);
        snprintf(line, sizeof line,
                 "%s{\"session\":%lu,\"name\":\"%s\",\"channel\":\"%s\",\"udp\":%s,\"talking\":%s,"
                 "\"self_mute\":%s,\"self_deaf\":%s,\"idle_ms\":%lu,\"udp_good\":%lu,\"udp_late\":%lu,\"udp_lost\":%lu}",
                 i ? "," : "", (unsigned long)u[i].session, name, chan, u[i].udp ? "true" : "false",
                 u[i].talking ? "true" : "false", u[i].self_mute ? "true" : "false", u[i].self_deaf ? "true" : "false",
                 (unsigned long)u[i].idle_ms, (unsigned long)u[i].udp_good, (unsigned long)u[i].udp_late, (unsigned long)u[i].udp_lost);
        httpd_resp_sendstr_chunk(req, line);
    }
    free(u);
    httpd_resp_sendstr_chunk(req, "]}");
    return httpd_resp_sendstr_chunk(req, NULL);
}

static esp_err_t get_root(httpd_req_t *req)
{
    char buf[200];
    int n = snprintf(buf, sizeof buf, "ntrak-server\ncertificate SHA-256 %s\nstatus: /api/status\n", ident->sha256_hex);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, buf, n);
}

esp_err_t web_start(const tls_identity_t *id)
{
    ident = id;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_open_sockets = 3;
    cfg.lru_purge_enable = true;
    cfg.stack_size = 5120;
    httpd_handle_t h;
    esp_err_t err = httpd_start(&h, &cfg);
    if (err != ESP_OK) { ESP_LOGE(TAG, "httpd_start: %s", esp_err_to_name(err)); return err; }
    static const httpd_uri_t heap = { .uri = "/api/heap", .method = HTTP_GET, .handler = get_heap };
    static const httpd_uri_t status = { .uri = "/api/status", .method = HTTP_GET, .handler = get_status };
    static const httpd_uri_t root = { .uri = "/", .method = HTTP_GET, .handler = get_root };
    httpd_register_uri_handler(h, &heap);
    httpd_register_uri_handler(h, &status);
    httpd_register_uri_handler(h, &root);
    ESP_LOGI(TAG, "page on port %d", cfg.server_port);
    return ESP_OK;
}
