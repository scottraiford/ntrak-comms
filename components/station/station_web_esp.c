// The remote-configuration page (docs/architecture.md, "Remote configuration
// and OTA"). Served only in remote-configuration mode: a boot in which audio and
// the Mumble client were never started, so the server's task and buffers come
// out of the memory they would have used.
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
// The page is the touch UI's equal, not its master: both go through the same
// commands, the same core, the same NVS writer. A save made here is applied by
// the restart that leaves this mode (the core does not reconnect in it).

#include "station_web_esp.h"
#include "station_nvs.h"
#include "contracts/station_config.h"
#include "contracts/station_schema.h"
#include "cJSON.h"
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
static char station_name[32];

extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[]   asm("_binary_index_html_end");
extern const uint8_t logo_jpg_start[]   asm("_binary_logo_jpg_start");
extern const uint8_t logo_jpg_end[]     asm("_binary_logo_jpg_end");

#define OTA_CHUNK      4096
#define BODY_MAX       8192
#define SCAN_WAIT_MS   8000

// ---------------------------------------------------------------- helpers

static esp_err_t reply_text(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, text);
}

static esp_err_t reply_json(httpd_req_t *req, cJSON *root)
{
    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!text) return reply_text(req, "500 Internal Server Error", "out of memory");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, text);
    free(text);
    return err;
}

// A copy of the published snapshot; the mutex is held for the memcpy only.
static station_snapshot_t *snapshot_copy(void)
{
    station_snapshot_t *s = heap_caps_malloc(sizeof *s, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s) return NULL;
    xSemaphoreTake(contracts->snapshot_mutex, portMAX_DELAY);
    memcpy(s, contracts->snapshot, sizeof *s);
    xSemaphoreGive(contracts->snapshot_mutex);
    return s;
}

static bool send_cmd(const station_cmd_t *cmd)
{
    return xQueueSend(contracts->cmd_q, cmd, pdMS_TO_TICKS(200)) == pdTRUE;
}

static bool kind_is_number(station_kind_t k)
{
    return k == STATION_KIND_NUMBER || k == STATION_KIND_DB || k == STATION_KIND_PALETTE;
}

static const char *kind_name(station_kind_t k)
{
    switch (k) {
    case STATION_KIND_TEXT: return "text";       case STATION_KIND_PASSWORD: return "password";
    case STATION_KIND_NUMBER: return "number";   case STATION_KIND_SSID: return "ssid";
    case STATION_KIND_CHANNEL: return "channel"; case STATION_KIND_PALETTE: return "palette";
    case STATION_KIND_DB: return "db";
    }
    return "text";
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

// ---------------------------------------------------------------- the page and its assets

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

// ---------------------------------------------------------------- schema, config, state

static esp_err_t get_schema(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *groups = cJSON_AddArrayToObject(root, "groups");
    size_t ng = 0, nf = 0;
    const station_group_t *g = station_groups(&ng);
    const station_schema_t *sc = station_schema(&nf);
    for (size_t k = 0; k < ng; k++) {
        cJSON *go = cJSON_CreateObject();
        cJSON_AddStringToObject(go, "id", g[k].id);
        cJSON_AddStringToObject(go, "title", g[k].title);
        cJSON *fields = cJSON_AddArrayToObject(go, "fields");
        bool per_button = false;
        for (size_t i = 0; i < nf; i++) {
            if (strcmp(sc[i].group, g[k].id)) continue;
            per_button = per_button || sc[i].per_button;
            cJSON *fo = cJSON_CreateObject();
            cJSON_AddStringToObject(fo, "key", sc[i].key);
            cJSON_AddStringToObject(fo, "label", sc[i].label);
            cJSON_AddStringToObject(fo, "kind", kind_name(sc[i].kind));
            cJSON_AddBoolToObject(fo, "perButton", sc[i].per_button);
            cJSON_AddNumberToObject(fo, "min", sc[i].min);
            cJSON_AddNumberToObject(fo, "max", sc[i].max);
            cJSON_AddNumberToObject(fo, "maxLen", sc[i].max_len);
            if (sc[i].help) cJSON_AddStringToObject(fo, "help", sc[i].help);
            cJSON_AddItemToArray(fields, fo);
        }
        cJSON_AddBoolToObject(go, "perButton", per_button);
        cJSON_AddItemToArray(groups, go);
    }
    cJSON_AddNumberToObject(root, "buttons", STATION_BUTTONS);
    cJSON *pal = cJSON_AddArrayToObject(root, "palette");
    for (int i = 0; i < STATION_PALETTE_N; i++) {
        char hex[8];
        snprintf(hex, sizeof hex, "#%06X", (unsigned)station_palette[i]);
        cJSON_AddItemToArray(pal, cJSON_CreateString(hex));
    }
    cJSON *pre = cJSON_AddArrayToObject(root, "dbPresets");
    for (int i = 0; i < STATION_DB_PRESETS; i++) {
        cJSON *po = cJSON_CreateObject();
        cJSON_AddStringToObject(po, "name", station_db_presets[i].name);
        cJSON_AddNumberToObject(po, "db", station_db_presets[i].db);
        cJSON_AddItemToArray(pre, po);
    }
    return reply_json(req, root);
}

static cJSON *config_value(const station_config_t *cfg, const station_schema_t *f, int index)
{
    char v[96];
    station_config_get_field(cfg, f->field, index, v, sizeof v);
    return kind_is_number(f->kind) ? cJSON_CreateNumber(atoi(v)) : cJSON_CreateString(v);
}

static cJSON *config_json(const station_config_t *cfg)
{
    cJSON *root = cJSON_CreateObject();
    size_t nf = 0;
    const station_schema_t *sc = station_schema(&nf);
    for (size_t i = 0; i < nf; i++) {
        if (!sc[i].per_button) { cJSON_AddItemToObject(root, sc[i].key, config_value(cfg, &sc[i], 0)); continue; }
        cJSON *arr = cJSON_AddArrayToObject(root, sc[i].key);
        for (int b = 0; b < STATION_BUTTONS; b++) cJSON_AddItemToArray(arr, config_value(cfg, &sc[i], b));
    }
    return root;
}

static esp_err_t get_config(httpd_req_t *req)
{
    station_snapshot_t *s = snapshot_copy();
    if (!s) return reply_text(req, "500 Internal Server Error", "out of memory");
    cJSON *root = config_json(&s->config);
    free(s);
    return reply_json(req, root);
}

// One SET_FIELD per value the body carries; absent keys are left alone.
static int apply_value(const station_schema_t *f, int index, const cJSON *v)
{
    station_cmd_t cmd = { .kind = STATION_CMD_SET_FIELD, .field = (uint8_t)f->field, .index = (uint8_t)index };
    if (kind_is_number(f->kind)) {
        if (!cJSON_IsNumber(v)) return 0;
        int32_t n = (int32_t)v->valuedouble;
        cmd.arg = n < f->min ? f->min : n > f->max ? f->max : n;
    } else {
        if (!cJSON_IsString(v)) return 0;
        snprintf(cmd.str, sizeof cmd.str, "%.*s", (int)f->max_len, v->valuestring);
    }
    return send_cmd(&cmd) ? 1 : 0;
}

static esp_err_t post_config(httpd_req_t *req)
{
    char *body = read_body(req);
    if (!body) return reply_text(req, "400 Bad Request", "body missing or larger than 8 KB");
    cJSON *in = cJSON_Parse(body);
    free(body);
    if (!in || !cJSON_IsObject(in)) { cJSON_Delete(in); return reply_text(req, "400 Bad Request", "not a JSON object"); }

    int applied = 0;
    size_t nf = 0;
    const station_schema_t *sc = station_schema(&nf);
    for (size_t i = 0; i < nf; i++) {
        const cJSON *v = cJSON_GetObjectItemCaseSensitive(in, sc[i].key);
        if (!v) continue;
        if (!sc[i].per_button) { applied += apply_value(&sc[i], 0, v); continue; }
        if (!cJSON_IsArray(v)) continue;
        for (int b = 0; b < STATION_BUTTONS && b < cJSON_GetArraySize(v); b++) applied += apply_value(&sc[i], b, cJSON_GetArrayItem(v, b));
    }
    cJSON_Delete(in);
    station_cmd_t save = { .kind = STATION_CMD_SAVE_CONFIG };
    if (!send_cmd(&save)) return reply_text(req, "503 Service Unavailable", "the station did not take the save");
    ESP_LOGI(TAG, "remote configuration: %d values saved", applied);
    vTaskDelay(pdMS_TO_TICKS(200));                   // the station task applies and publishes
    return get_config(req);                          // what it holds now
}

static esp_err_t get_state(httpd_req_t *req)
{
    station_snapshot_t *s = snapshot_copy();
    if (!s) return reply_text(req, "500 Internal Server Error", "out of memory");
    const esp_partition_t *run = esp_ota_get_running_partition();
    const esp_app_desc_t *d = esp_app_get_description();
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "name", s->config.name);
    cJSON_AddStringToObject(root, "ip", s->ip);
    cJSON_AddStringToObject(root, "version", d->version);
    cJSON_AddStringToObject(root, "built", d->date);
    cJSON_AddStringToObject(root, "partition", run ? run->label : "?");
    cJSON_AddNumberToObject(root, "memInternal", s->mem_internal_free);
    cJSON_AddNumberToObject(root, "memPsram", s->mem_psram_free);
    cJSON_AddBoolToObject(root, "headset", s->headset_present);
    cJSON *ch = cJSON_AddArrayToObject(root, "channels");
    for (int i = 0; i < s->channel_count; i++) cJSON_AddItemToArray(ch, cJSON_CreateString(s->channels[i].path));
    cJSON *scan = cJSON_AddArrayToObject(root, "scan");
    for (int i = 0; i < s->scan_count; i++) {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "ssid", s->scan[i].ssid);
        cJSON_AddBoolToObject(e, "secure", s->scan[i].secure);
        cJSON_AddNumberToObject(e, "rssi", s->scan[i].rssi);
        cJSON_AddItemToArray(scan, e);
    }
    free(s);
    return reply_json(req, root);
}

// Starts a scan and waits for its result (the core clears scan_count first).
static esp_err_t post_scan(httpd_req_t *req)
{
    station_cmd_t cmd = { .kind = STATION_CMD_WIFI_SCAN };
    if (!send_cmd(&cmd)) return reply_text(req, "503 Service Unavailable", "the station did not take the scan");
    for (int waited = 0; waited < SCAN_WAIT_MS; waited += 250) {
        vTaskDelay(pdMS_TO_TICKS(250));
        xSemaphoreTake(contracts->snapshot_mutex, portMAX_DELAY);
        uint8_t n = contracts->snapshot->scan_count;
        xSemaphoreGive(contracts->snapshot_mutex);
        if (n) break;
    }
    return get_state(req);
}

static esp_err_t post_restart(httpd_req_t *req)
{
    reply_text(req, "200 OK", "Restarting into normal operation. Saved settings, WiFi included, apply now.");
    station_cmd_t cmd = { .kind = STATION_CMD_UPDATE_MODE, .arg = 0 };   // the glue clears the flag and restarts
    send_cmd(&cmd);
    return ESP_OK;
}

// ---------------------------------------------------------------- firmware

static void restart_cb(void *arg) { (void)arg; esp_restart(); }

static esp_err_t post_image(httpd_req_t *req)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) return reply_text(req, "500 Internal Server Error", "no inactive OTA partition");
    char msg[200];
    if (req->content_len == 0 || req->content_len > part->size) {
        snprintf(msg, sizeof msg, "Rejected: %u bytes does not fit the %u-byte slot %s.", (unsigned)req->content_len, (unsigned)part->size, part->label);
        return reply_text(req, "400 Bad Request", msg);
    }
    uint8_t *buf = heap_caps_malloc(OTA_CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) return reply_text(req, "500 Internal Server Error", "no memory for the receive buffer");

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
        return reply_text(req, "400 Bad Request", msg);
    }
    esp_app_desc_t d;
    const char *ver = esp_ota_get_partition_description(part, &d) == ESP_OK ? d.version : "?";
    station_nvs_set_update_flag(false);               // the new image boots normally and must prove itself
    snprintf(msg, sizeof msg, "Wrote %s to %s. Restarting into it; if it cannot reach the server within 5 minutes it rolls back.", ver, part->label);
    ESP_LOGW(TAG, "%s", msg);
    reply_text(req, "200 OK", msg);
    const esp_timer_create_args_t ta = { .callback = restart_cb, .name = "ota-restart" };
    esp_timer_handle_t t;
    if (esp_timer_create(&ta, &t) == ESP_OK) esp_timer_start_once(t, 1500 * 1000);   // let the reply leave first
    return ESP_OK;
}

// ---------------------------------------------------------------- entry point

esp_err_t station_web_start(const contracts_t *c, const char *name)
{
    if (server) return ESP_OK;
    contracts = c;
    snprintf(station_name, sizeof station_name, "%s", name ? name : "");
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;              // esp_ota_end verifies an RSA signature on this stack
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
