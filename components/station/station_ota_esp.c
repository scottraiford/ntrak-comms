// The update page, served only in update mode (docs/architecture.md, "OTA").
//
// GET /ota         the page: a file picker and an Upload button
// GET /ota/status  one line about the running image
// POST /ota        the image, raw, into the inactive slot; verified (signature
//                  included) by esp_ota_end, then restart into it
//
// Nothing here runs in a normal boot: update mode is a boot in which audio and
// the Mumble client were never started, so the server's task and buffers come
// out of the memory they would have used.

#include "station_ota_esp.h"
#include "station_nvs.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_system.h"
#include <string.h>

static const char *TAG = "ota";
static httpd_handle_t server;
static char station_name[32];

#define OTA_CHUNK 4096

static const char PAGE[] =
"<!doctype html><meta charset=utf-8><meta name=viewport content=\"width=device-width\">"
"<title>NTrak Comms update</title>"
"<style>body{font:16px system-ui,sans-serif;margin:2em auto;max-width:32em;padding:0 1em;background:#1d4a2e;color:#fad97a}"
"button,input{font:inherit}#o{white-space:pre-wrap;margin-top:1em}</style>"
"<h1>Station update</h1><p id=s>...</p>"
"<p><input type=file id=f accept=.bin> <button id=b>Upload</button></p><div id=o></div>"
"<script>"
"fetch('/ota/status').then(r=>r.text()).then(t=>s.textContent=t);"
"b.onclick=async()=>{const x=f.files[0];if(!x)return;b.disabled=true;"
"o.textContent='Uploading '+x.name+' ('+x.size+' bytes)...';"
"try{const r=await fetch('/ota',{method:'POST',body:x});o.textContent=await r.text();}"
"catch(e){o.textContent='Failed: '+e;}b.disabled=false;};"
"</script>";

static esp_err_t reply(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, text);
}

static esp_err_t get_page(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, PAGE, sizeof PAGE - 1);
}

static esp_err_t get_root(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "/ota");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t get_status(httpd_req_t *req)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    const esp_app_desc_t *d = esp_app_get_description();
    char line[200];
    snprintf(line, sizeof line, "Station \"%s\": running %s from %s, built %s %s. Free memory: %u KB internal.",
             station_name, d->version, run ? run->label : "?", d->date, d->time,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
    return reply(req, "200 OK", line);
}

static void restart_cb(void *arg) { (void)arg; esp_restart(); }

static esp_err_t post_image(httpd_req_t *req)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) return reply(req, "500 Internal Server Error", "no inactive OTA partition");
    char msg[160];
    if (req->content_len == 0 || req->content_len > part->size) {
        snprintf(msg, sizeof msg, "Rejected: %u bytes does not fit the %u-byte slot %s.", (unsigned)req->content_len, (unsigned)part->size, part->label);
        return reply(req, "400 Bad Request", msg);
    }
    uint8_t *buf = heap_caps_malloc(OTA_CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) return reply(req, "500 Internal Server Error", "no memory for the receive buffer");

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
    if (err == ESP_OK) err = esp_ota_end(h);          // header, checksum, SHA-256 and the signature block
    else if (h) esp_ota_abort(h);
    if (err == ESP_OK) err = esp_ota_set_boot_partition(part);
    free(buf);

    if (err != ESP_OK) {
        const char *why = err == ESP_ERR_OTA_VALIDATE_FAILED ? "the image failed validation (not signed with this station's key, or corrupt)" : esp_err_to_name(err);
        ESP_LOGE(TAG, "update failed: %s", why);
        snprintf(msg, sizeof msg, "Rejected: %s. The running firmware is unchanged.", why);
        return reply(req, "400 Bad Request", msg);
    }
    esp_app_desc_t d;
    const char *ver = esp_ota_get_partition_description(part, &d) == ESP_OK ? d.version : "?";
    station_nvs_set_update_flag(false);               // the new image boots normally and must prove itself
    snprintf(msg, sizeof msg, "Wrote %s to %s. Restarting into it; if it cannot reach the server within 5 minutes it rolls back.", ver, part->label);
    ESP_LOGW(TAG, "%s", msg);
    reply(req, "200 OK", msg);
    const esp_timer_create_args_t ta = { .callback = restart_cb, .name = "ota-restart" };
    esp_timer_handle_t t;
    if (esp_timer_create(&ta, &t) == ESP_OK) esp_timer_start_once(t, 1500 * 1000);   // let the reply leave first
    return ESP_OK;
}

esp_err_t station_ota_start(const char *name)
{
    if (server) return ESP_OK;
    snprintf(station_name, sizeof station_name, "%s", name ? name : "");
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;              // esp_ota_end verifies an RSA signature on this stack
    cfg.max_open_sockets = 3;
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 15;
    esp_err_t err = httpd_start(&server, &cfg);
    if (err != ESP_OK) { ESP_LOGE(TAG, "httpd: %s", esp_err_to_name(err)); return err; }
    static const httpd_uri_t uris[] = {
        { .uri = "/",           .method = HTTP_GET,  .handler = get_root },
        { .uri = "/ota",        .method = HTTP_GET,  .handler = get_page },
        { .uri = "/ota/status", .method = HTTP_GET,  .handler = get_status },
        { .uri = "/ota",        .method = HTTP_POST, .handler = post_image },
    };
    for (size_t i = 0; i < sizeof uris / sizeof uris[0]; i++) httpd_register_uri_handler(server, &uris[i]);
    ESP_LOGW(TAG, "serving the update page; internal heap free %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    return ESP_OK;
}
