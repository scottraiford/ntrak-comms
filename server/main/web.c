#include "web.h"

#include <stdio.h>
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "tls_listener.h"

static const char *TAG = "web";
static const tls_identity_t *ident;

static esp_err_t get_heap(httpd_req_t *req)
{
    tls_listener_stats_t s;
    tls_listener_stats(&s);
    char buf[384];
    int n = snprintf(buf, sizeof buf,
        "{\"free\":%u,\"min_free\":%u,\"largest\":%u,\"clients\":%d,\"handshaking\":%d,"
        "\"accepted\":%lu,\"refused\":%lu,\"failed\":%lu,\"closed\":%lu,"
        "\"handshake_ms_last\":%lu,\"handshake_ms_max\":%lu,\"uptime_s\":%lu}",
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
        s.clients, s.handshaking, (unsigned long)s.accepted, (unsigned long)s.refused,
        (unsigned long)s.failed, (unsigned long)s.closed,
        (unsigned long)s.handshake_ms_last, (unsigned long)s.handshake_ms_max,
        (unsigned long)(esp_timer_get_time() / 1000000));
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, n);
}

static esp_err_t get_root(httpd_req_t *req)
{
    char buf[160];
    int n = snprintf(buf, sizeof buf, "ntrak-server\ncertificate SHA-256 %s\n", ident->sha256_hex);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, buf, n);
}

esp_err_t web_start(const tls_identity_t *id)
{
    ident = id;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_open_sockets = 3;
    cfg.lru_purge_enable = true;
    cfg.stack_size = 4096;
    httpd_handle_t h;
    esp_err_t err = httpd_start(&h, &cfg);
    if (err != ESP_OK) { ESP_LOGE(TAG, "httpd_start: %s", esp_err_to_name(err)); return err; }
    static const httpd_uri_t heap = { .uri = "/api/heap", .method = HTTP_GET, .handler = get_heap };
    static const httpd_uri_t root = { .uri = "/", .method = HTTP_GET, .handler = get_root };
    httpd_register_uri_handler(h, &heap);
    httpd_register_uri_handler(h, &root);
    ESP_LOGI(TAG, "page on port %d", cfg.server_port);
    return ESP_OK;
}
