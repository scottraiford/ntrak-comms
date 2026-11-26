// The remote-configuration page on the device (docs/architecture.md, "Remote
// configuration and OTA"). Served only in remote-configuration mode: a boot in
// which audio and the Mumble client were never started, so the server's task
// and buffers come out of the memory they would have used.
//
//   GET  /              the page (web/index.html, embedded); /ota redirects here
//   GET  /logo.jpg      the club logo for the header (embedded)
//   GET  /api/schema    the configuration schema (contracts/station_schema.c)
//   GET  /api/config    the saved configuration, keyed by schema key
//   POST /api/config    the same shape back: SET_FIELD per key, then SAVE_CONFIG
//   GET  /api/state     name, address, version, memory, cached channels, scan results
//   POST /api/scan      a WiFi scan; answers with the results
//   POST /api/restart   leave remote configuration: clear the flag and restart
//   POST /ota           a signed firmware image into the inactive slot, then restart
//
// The JSON is station_web_api.c, shared with the Mac app; this file is the
// esp_http_server glue and the flash write.

#include "station_web_esp.h"
#include "station_web_api.h"
#include "station_nvs.h"
#include "station_syslog.h"
#include "station_log.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdlib.h>
#include <string.h>

static const char *TAG = "web";
static httpd_handle_t server;
static const contracts_t *contracts;
static station_web_io_t io;

extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[]   asm("_binary_index_html_end");
extern const uint8_t logo_jpg_start[]   asm("_binary_logo_jpg_start");
extern const uint8_t logo_jpg_end[]     asm("_binary_logo_jpg_end");

#define OTA_CHUNK      4096
#define BODY_MAX       8192
#define SCAN_WAIT_MS   8000

// ---------------------------------------------------------------- the io the api runs on

static void io_snapshot(void *ctx, station_snapshot_t *out)
{
    (void)ctx;
    xSemaphoreTake(contracts->snapshot_mutex, portMAX_DELAY);
    memcpy(out, contracts->snapshot, sizeof *out);
    xSemaphoreGive(contracts->snapshot_mutex);
}

static bool io_send(void *ctx, const station_cmd_t *cmd)
{
    (void)ctx;
    return xQueueSend(contracts->cmd_q, cmd, pdMS_TO_TICKS(200)) == pdTRUE;
}

static void io_sleep(int ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }

// ---------------------------------------------------------------- helpers

static esp_err_t reply_text(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, text);
}

static esp_err_t reply_json(httpd_req_t *req, char *text)
{
    if (!text) return reply_text(req, "500 Internal Server Error", "out of memory");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, text);
    free(text);
    return err;
}

static station_snapshot_t *snapshot_copy(void)
{
    station_snapshot_t *s = heap_caps_malloc(sizeof *s, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s) io_snapshot(NULL, s);
    return s;
}

// Reads the body into a NUL-terminated PSRAM buffer; NULL when too large or cut short.
static char *read_body(httpd_req_t *req)
{
    if (req->content_len == 0 || req->content_len > BODY_MAX) return NULL;
    char *buf = heap_caps_malloc(req->content_len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return NULL;
    size_t got = 0;
    while (got < req->content_len) {
        int n = httpd_req_recv(req, buf + got, req->content_len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) { free(buf); return NULL; }
        got += (size_t)n;
    }
    buf[got] = 0;
    return buf;
}

// ---------------------------------------------------------------- handlers

static esp_err_t get_page(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, (const char *)index_html_start, index_html_end - index_html_start - 1);   // minus the NUL
}

static esp_err_t get_logo(httpd_req_t *req)
{
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, (const char *)logo_jpg_start, logo_jpg_end - logo_jpg_start);
}

static esp_err_t get_redirect_root(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "/");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t get_schema(httpd_req_t *req) { return reply_json(req, station_web_schema_json()); }

static esp_err_t get_config(httpd_req_t *req)
{
    station_snapshot_t *s = snapshot_copy();
    if (!s) return reply_text(req, "500 Internal Server Error", "out of memory");
    char *text = station_web_config_json(s);
    free(s);
    return reply_json(req, text);
}

static esp_err_t get_state(httpd_req_t *req)
{
    station_snapshot_t *s = snapshot_copy();
    if (!s) return reply_text(req, "500 Internal Server Error", "out of memory");
    char *text = station_web_state_json(s, &io);
    free(s);
    return reply_json(req, text);
}

static esp_err_t post_config(httpd_req_t *req)
{
    char *body = read_body(req);
    if (!body) return reply_text(req, "400 Bad Request", "body missing or larger than 8 KB");
    int applied = station_web_apply_json(&io, body);
    free(body);
    if (applied == -1) return reply_text(req, "400 Bad Request", "not a JSON object");
    if (applied == -2) return reply_text(req, "503 Service Unavailable", "the station did not take the save");
    ESP_LOGI(TAG, "remote configuration: %d values saved", applied);
    vTaskDelay(pdMS_TO_TICKS(200));                   // the station task applies and publishes
    return get_config(req);                          // what it holds now
}

static esp_err_t post_scan(httpd_req_t *req)
{
    station_web_scan(&io, SCAN_WAIT_MS);
    return get_state(req);
}

static esp_err_t post_restart(httpd_req_t *req)
{
    reply_text(req, "200 OK", "Restarting into normal operation. Saved settings, WiFi included, apply now.");
    station_cmd_t cmd = { .kind = STATION_CMD_UPDATE_MODE, .arg = 0 };   // the glue clears the flag and restarts
    io_send(NULL, &cmd);
    return ESP_OK;
}

// ---------------------------------------------------------------- firmware

static void restart_cb(void *arg) { (void)arg; esp_restart(); }

static esp_err_t post_image(httpd_req_t *req)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) return reply_text(req, "500 Internal Server Error", "This station has no space set aside for an update.");
    char msg[200];
    if (req->content_len == 0 || req->content_len > part->size) {
        snprintf(msg, sizeof msg, "Rejected: the file (%u bytes) is not a firmware image that fits this station (up to %u bytes).", (unsigned)req->content_len, (unsigned)part->size);
        return reply_text(req, "400 Bad Request", msg);
    }
    uint8_t *buf = heap_caps_malloc(OTA_CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) return reply_text(req, "500 Internal Server Error", "The station is short of memory; restart it and try again.");

    ESP_LOGI(TAG, "receiving %u bytes into %s", (unsigned)req->content_len, part->label);
    esp_ota_handle_t h = 0;
    esp_err_t err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &h);
    size_t left = req->content_len;
    while (err == ESP_OK && left > 0) {
        int n = httpd_req_recv(req, (char *)buf, left < OTA_CHUNK ? left : OTA_CHUNK);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) { err = ESP_FAIL; break; }
        err = esp_ota_write(h, buf, (size_t)n);
        left -= (size_t)n;
    }
    if (err == ESP_OK) err = esp_ota_end(h);          // header, chip, checksum and SHA-256
    else if (h) esp_ota_abort(h);
    if (err == ESP_OK) err = esp_ota_set_boot_partition(part);
    free(buf);

    if (err != ESP_OK) {
        const char *why = err == ESP_ERR_OTA_VALIDATE_FAILED ? "the file is damaged, or is not firmware for this station"
                        : "the upload was interrupted, or the file is not a firmware image for this station";
        ESP_LOGE(TAG, "update failed: %s (%s)", why, esp_err_to_name(err));
        { char m[200]; size_t n = station_syslog_kv(m, sizeof m, 0, "event", "rejected"); station_syslog_kv(m, sizeof m, n, "reason", why); station_log_event(SYSLOG_WARNING, "ota", m); }
        snprintf(msg, sizeof msg, "Rejected: %s. The running firmware is unchanged.", why);
        return reply_text(req, "400 Bad Request", msg);
    }
    esp_app_desc_t d;
    const char *ver = esp_ota_get_partition_description(part, &d) == ESP_OK ? d.version : "?";
    station_nvs_set_update_flag(false);               // the new image boots normally and must prove itself
    snprintf(msg, sizeof msg, "Installed version %s. Restarting into it; if it cannot reach the server within five minutes, the station goes back to the version it was running.", ver);
    ESP_LOGW(TAG, "%s", msg);
    { char m[160]; size_t n = station_syslog_kv(m, sizeof m, 0, "event", "written"); station_syslog_kv(m, sizeof m, n, "version", ver); station_log_event(SYSLOG_NOTICE, "ota", m); }
    reply_text(req, "200 OK", msg);
    const esp_timer_create_args_t ta = { .callback = restart_cb, .name = "ota-restart" };
    esp_timer_handle_t t;
    if (esp_timer_create(&ta, &t) == ESP_OK) esp_timer_start_once(t, 1500 * 1000);   // let the reply leave first
    return ESP_OK;
}

// ---------------------------------------------------------------- entry point

esp_err_t station_web_start(const contracts_t *c, const char *name)
{
    (void)name;
    if (server) return ESP_OK;
    contracts = c;
    const esp_partition_t *run = esp_ota_get_running_partition();
    io = (station_web_io_t){ .snapshot = io_snapshot, .send = io_send, .sleep_ms = io_sleep,
                             .version = esp_app_get_description()->version, .built = esp_app_get_description()->date,
                             .partition = run ? run->label : "?" };
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;              // sized for the RSA check updates no longer have; not re-measured since
    cfg.max_open_sockets = 4;
    cfg.max_uri_handlers = 12;
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 15;
    esp_err_t err = httpd_start(&server, &cfg);
    if (err != ESP_OK) { ESP_LOGE(TAG, "httpd: %s", esp_err_to_name(err)); return err; }
    static const httpd_uri_t uris[] = {
        { .uri = "/",            .method = HTTP_GET,  .handler = get_page },
        { .uri = "/index.html",  .method = HTTP_GET,  .handler = get_page },
        { .uri = "/logo.jpg",    .method = HTTP_GET,  .handler = get_logo },
        { .uri = "/ota",         .method = HTTP_GET,  .handler = get_redirect_root },
        { .uri = "/ota",         .method = HTTP_POST, .handler = post_image },
        { .uri = "/api/schema",  .method = HTTP_GET,  .handler = get_schema },
        { .uri = "/api/config",  .method = HTTP_GET,  .handler = get_config },
        { .uri = "/api/config",  .method = HTTP_POST, .handler = post_config },
        { .uri = "/api/state",   .method = HTTP_GET,  .handler = get_state },
        { .uri = "/api/scan",    .method = HTTP_POST, .handler = post_scan },
        { .uri = "/api/restart", .method = HTTP_POST, .handler = post_restart },
    };
    for (size_t i = 0; i < sizeof uris / sizeof uris[0]; i++) httpd_register_uri_handler(server, &uris[i]);
    ESP_LOGW(TAG, "serving remote configuration; internal heap free %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    return ESP_OK;
}
