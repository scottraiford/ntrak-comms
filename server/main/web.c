#include "web.h"
#include "board.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "config_nvs.h"
#include "control.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "logsink.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"
#include "net.h"
#include "server_core/srv_syslog.h"
#if BOARD_TAILSCALE
#include "tailscale.h"
#endif
#if BOARD_SPEAKER
#include "speaker.h"
#endif

static const char *TAG = "web";

#define OTA_CHUNK   4096
#define BODY_MAX    4096
#define SCAN_MAX      20

extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[]   asm("_binary_index_html_end");
extern const uint8_t logo_jpg_start[]   asm("_binary_logo_jpg_start");
extern const uint8_t logo_jpg_end[]     asm("_binary_logo_jpg_end");

static const tls_identity_t *ident;
static char cert_next[65];                      // a reissued certificate, in use after the restart
static server_config_t running, saved;     // saved: what NVS holds now, maybe changed since boot
static uint16_t limit;
#if BOARD_WIFI
static net_ap_t scan[SCAN_MAX];
static int scan_n;
#endif

// ---------------------------------------------------------------- helpers

static esp_err_t send_json(httpd_req_t *req, cJSON *root)
{
    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!text) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t r = httpd_resp_sendstr(req, text);
    free(text);
    return r;
}

static esp_err_t reply_text(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, text);
}

static void restart_cb(void *arg) { (void)arg; esp_restart(); }

static void restart_soon(void)
{
    const esp_timer_create_args_t ta = { .callback = restart_cb, .name = "restart" };
    esp_timer_handle_t t;
    if (esp_timer_create(&ta, &t) == ESP_OK) esp_timer_start_once(t, 1500 * 1000);   // let the reply leave first
}

// Field by field (bytes after a string's NUL may differ); passwords, which the
// page never sees, count too - all but the admin password, which applies at once.
static bool restart_needed(void)
{
    size_t nf;
    const scf_field_t *f = server_config_fields(&nf);
    for (size_t i = 0; i < nf; i++) {
        if (f[i].off == offsetof(server_config_t, admin_password)) continue;
        if (f[i].type == 's' ? strcmp(server_config_str(&running, &f[i]), server_config_str(&saved, &f[i]))
                             : server_config_int(&running, &f[i]) != server_config_int(&saved, &f[i])) return true;
    }
    return cert_next[0] != 0;
}

// ---------------------------------------------------------------- the admin password

// Changes from the page - every POST - need the admin password (Server, Admin
// password), sent as HTTP Basic authorization with any user name. None is needed
// while no password is set, or while firmware upload is open: for ten minutes
// after someone at the server powered it on or reset it, the same proof of
// presence upload asks for, so a forgotten password can be replaced there. A
// wrong one is logged with where it came from and answered a second late.

static void peer_ip(httpd_req_t *req, char *buf, size_t cap)
{
    struct sockaddr_storage a;
    socklen_t n = sizeof a;
    snprintf(buf, cap, "?");
    if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&a, &n) != 0) return;
    if (a.ss_family == AF_INET) inet_ntop(AF_INET, &((struct sockaddr_in *)&a)->sin_addr, buf, cap);
    else if (a.ss_family == AF_INET6) {
        const uint8_t *b = ((struct sockaddr_in6 *)&a)->sin6_addr.s6_addr;
        static const uint8_t v4mapped[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };
        if (!memcmp(b, v4mapped, sizeof v4mapped)) inet_ntop(AF_INET, b + 12, buf, cap);
        else inet_ntop(AF_INET6, b, buf, cap);
    }
}

static bool same(const char *a, const char *b)          // in time that does not depend on where they differ
{
    size_t na = strlen(a), nb = strlen(b);
    unsigned d = na != nb;
    for (size_t i = 0; i < nb; i++) d |= (unsigned char)a[i < na ? i : na] ^ (unsigned char)b[i];
    return d == 0;
}

// 1 the right password, 0 none given, -1 a wrong one (logged, after a second).
static int password_given(httpd_req_t *req)
{
    char hdr[160], ip[48];                              // "Basic " and 4/3 of ":" plus 63 bytes fit
    esp_err_t e = httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof hdr);
    if (e == ESP_ERR_NOT_FOUND) return 0;
    unsigned char dec[sizeof hdr];
    size_t n = 0;
    const char *pw = NULL;
    if (e == ESP_OK && !strncasecmp(hdr, "Basic ", 6) &&
        mbedtls_base64_decode(dec, sizeof dec - 1, &n, (const unsigned char *)hdr + 6, strlen(hdr + 6)) == 0) {
        dec[n] = 0;
        pw = strchr((const char *)dec, ':');
    }
    if (pw && same(pw + 1, saved.admin_password)) return 1;
    peer_ip(req, ip, sizeof ip);
    char m[96];
    snprintf(m, sizeof m, "event=\"refused\" reason=\"wrong password\" from=\"%s\"", ip);
    logsink_line(SRV_LOG_WARNING, "web", m);
    vTaskDelay(pdMS_TO_TICKS(1000));                    // guessing costs a second a try
    return -1;
}

static bool may_change(httpd_req_t *req)
{
    return !saved.admin_password[0] || web_ota_seconds_left() > 0 || password_given(req) == 1;
}

static esp_err_t refuse(httpd_req_t *req)
{
    return reply_text(req, "401 Unauthorized", "This needs the admin password.");
}

// The page checks a password before it keeps it: 200 when it is right (or none
// is set), 401 when not - checked even while upload is open, which would let
// anything through.
static esp_err_t post_unlock(httpd_req_t *req)
{
    if (!saved.admin_password[0]) return reply_text(req, "200 OK", "No password is set.");
    if (password_given(req) != 1) return refuse(req);
    char ip[48], m[80];
    peer_ip(req, ip, sizeof ip);
    snprintf(m, sizeof m, "event=\"unlocked\" from=\"%s\"", ip);
    logsink_line(SRV_LOG_INFO, "web", m);
    return reply_text(req, "200 OK", "Unlocked.");
}

// The secrets the page shows - each channel's access token and Tailscale's sign-in
// link - are in no GET: only here, behind the admin password (open while none is
// set, or upload is open). The page asks again when secretsGen changes.
static uint32_t secrets_changed;                        // bumped when a token is set
static uint32_t secrets_gen(void)
{
    uint32_t h = 2166136261u ^ secrets_changed;         // FNV-1a over the sign-in link, so a new link counts
#if BOARD_TAILSCALE
    static ts_status_t ts;                              // the httpd task only
    ts_status(&ts);
    if (ts.needs_login) for (const char *p = ts.login; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
#endif
    return h;
}

#if BOARD_TAILSCALE
// The Tailscale card's "Join another tailnet": the auth key is removed (else it
// would join the same tailnet again) and the client starts over as a new device,
// so Tailscale hands out a fresh sign-in link (ts_forget). Mumble clients on the
// tailnet drop until it is signed in again; the LAN is untouched.
static esp_err_t post_tailscale_forget(httpd_req_t *req)
{
    if (!may_change(req)) return refuse(req);
    if (saved.ts_key[0] || running.ts_key[0]) {
        server_config_t next = saved;
        next.ts_key[0] = 0;
        if (config_save(&next) != ESP_OK) return reply_text(req, "500 Internal Server Error", "Could not save to flash.");
        saved.ts_key[0] = 0;
        running.ts_key[0] = 0;
    }
    ts_forget();
    secrets_changed++;
    logsink_line(SRV_LOG_NOTICE, "tailscale", "event=\"forget\" by=\"page\"");
    return reply_text(req, "200 OK", "Leaving the tailnet. A new sign-in link appears here in a few seconds.");
}
#endif

static esp_err_t post_secrets(httpd_req_t *req)
{
    if (!may_change(req)) return refuse(req);
    cJSON *root = cJSON_CreateObject();
    cJSON *tk = cJSON_AddObjectToObject(root, "tokens");          // by channel id, the locked ones only
    core_lock();
    srv_t *s = control_core();
    for (int i = 2; s && i < SRV_CHANNELS_MAX; i++) {
        const char *t = srv_channel_token(s, (uint32_t)i);
        char id[4];
        snprintf(id, sizeof id, "%d", i);
        if (t && t[0]) cJSON_AddStringToObject(tk, id, t);
    }
    core_unlock();
#if BOARD_TAILSCALE
    static ts_status_t ts;
    ts_status(&ts);
    if (ts.needs_login) cJSON_AddStringToObject(root, "tailscaleLogin", ts.login);
#endif
    return send_json(req, root);
}

// ---------------------------------------------------------------- the page

static esp_err_t get_index(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, (const char *)index_html_start, index_html_end - index_html_start);
}

static esp_err_t get_logo(httpd_req_t *req)
{
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, (const char *)logo_jpg_start, logo_jpg_end - logo_jpg_start);
}

// ---------------------------------------------------------------- configuration

static const char *kind_name(scf_kind_t k)
{
    switch (k) {
    case SCF_PASSWORD: return "password";
    case SCF_NUMBER:   return "number";
    case SCF_SSID:     return "ssid";
    case SCF_CHOICE:   return "choice";
    default:           return "text";
    }
}

static esp_err_t get_schema(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *gs = cJSON_AddArrayToObject(root, "groups");
    size_t ng, nf;
    const scf_group_t *g = server_config_groups(&ng);
    const scf_field_t *f = server_config_fields(&nf);
    for (size_t k = 0; k < ng; k++) {
        if (!server_config_group_shown(&g[k], BOARD_CAPS)) continue;      // nothing for this board
        cJSON *go = cJSON_CreateObject();
        cJSON_AddStringToObject(go, "id", g[k].id);
        cJSON_AddStringToObject(go, "title", g[k].title);
        if (g[k].live) cJSON_AddBoolToObject(go, "live", true);
        cJSON *fs = cJSON_AddArrayToObject(go, "fields");
        for (size_t i = 0; i < nf; i++) {
            if (strcmp(f[i].group, g[k].id) || !server_config_shown(&f[i], BOARD_CAPS)) continue;
            cJSON *fo = cJSON_CreateObject();
            cJSON_AddStringToObject(fo, "key", f[i].key);
            cJSON_AddStringToObject(fo, "label", f[i].label);
            cJSON_AddStringToObject(fo, "kind", kind_name(f[i].kind));
            cJSON_AddNumberToObject(fo, "min", f[i].min);
            cJSON_AddNumberToObject(fo, "max", !strcmp(f[i].key, "max_users") ? limit : f[i].max);
            cJSON_AddNumberToObject(fo, "maxLen", f[i].max_len);
            if (f[i].help) cJSON_AddStringToObject(fo, "help", f[i].help);
            if (f[i].n_choices) {
                cJSON *ch = cJSON_AddArrayToObject(fo, "choices");
                for (int c = 0; c < f[i].n_choices; c++) cJSON_AddItemToArray(ch, cJSON_CreateString(f[i].choices[c]));
            }
            cJSON_AddItemToArray(fs, fo);
        }
        cJSON_AddItemToArray(gs, go);
    }
    return send_json(req, root);
}

static cJSON *config_json(const server_config_t *c)
{
    cJSON *root = cJSON_CreateObject();
    size_t nf;
    const scf_field_t *f = server_config_fields(&nf);
    for (size_t i = 0; i < nf; i++) {
        if (!server_config_shown(&f[i], BOARD_CAPS)) continue;
        if (f[i].kind == SCF_PASSWORD) {                                              // never sent back; whether one is set is
            cJSON_AddStringToObject(root, f[i].key, "");
            if (server_config_str(c, &f[i])[0]) {
                cJSON *set = cJSON_GetObjectItem(root, "_set");
                if (!set) set = cJSON_AddArrayToObject(root, "_set");
                cJSON_AddItemToArray(set, cJSON_CreateString(f[i].key));
            }
        }
        else if (f[i].type == 's') cJSON_AddStringToObject(root, f[i].key, server_config_str(c, &f[i]));
        else cJSON_AddNumberToObject(root, f[i].key, server_config_int(c, &f[i]));
    }
    cJSON_AddBoolToObject(root, "_restartNeeded", restart_needed());
    return root;
}

static esp_err_t get_config(httpd_req_t *req) { return send_json(req, config_json(&saved)); }

static esp_err_t post_config(httpd_req_t *req)
{
    if (!may_change(req)) return refuse(req);
    if (req->content_len == 0 || req->content_len > BODY_MAX) return reply_text(req, "400 Bad Request", "Expected a JSON object.");
    char *body = malloc(req->content_len + 1);
    if (!body) return reply_text(req, "500 Internal Server Error", "No memory.");
    size_t got = 0;
    while (got < req->content_len) {
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) { free(body); return ESP_FAIL; }
        got += (size_t)n;
    }
    body[got] = 0;
    cJSON *in = cJSON_Parse(body);
    free(body);
    if (!cJSON_IsObject(in)) { cJSON_Delete(in); return reply_text(req, "400 Bad Request", "Expected a JSON object."); }

    server_config_t next = saved;
    char err[160] = "";
    size_t nf;
    const scf_field_t *f = server_config_fields(&nf);
    for (size_t i = 0; i < nf && !err[0]; i++) {
        cJSON *v = cJSON_GetObjectItemCaseSensitive(in, f[i].key);
        if (!v || !server_config_shown(&f[i], BOARD_CAPS)) continue;      // not a setting on this board
        const char *why;
        if (cJSON_IsNull(v)) why = server_config_clear(&next, &f[i]);              // a password removed
        else if (f[i].type == 's') why = cJSON_IsString(v) ? server_config_set_str(&next, &f[i], v->valuestring) : "expected text";
        else why = cJSON_IsNumber(v) ? server_config_set_int(&next, &f[i], (long)v->valuedouble, limit) : "expected a number";
        if (why) snprintf(err, sizeof err, "%s: %s", f[i].label, why);
    }
    cJSON_Delete(in);
    const char *why = err[0] ? NULL : server_config_check(&next);
    if (why) snprintf(err, sizeof err, "%s", why);
    if (err[0]) return reply_text(req, "400 Bad Request", err);
    if (config_save(&next) != ESP_OK) return reply_text(req, "500 Internal Server Error", "Could not save to flash.");
    {                                                   // syslog: every changed key, the password only by name
        char m[256];
        size_t k = 0;
        for (size_t i = 0; i < nf; i++) {
            bool changed = f[i].type == 's' ? strcmp(server_config_str(&saved, &f[i]), server_config_str(&next, &f[i]))
                                            : server_config_int(&saved, &f[i]) != server_config_int(&next, &f[i]);
            if (!changed) continue;
            if (f[i].kind == SCF_PASSWORD) k = srv_syslog_kv(m, sizeof m, k, f[i].key, server_config_str(&next, &f[i])[0] ? "***" : "");
            else if (f[i].type == 's') k = srv_syslog_kv(m, sizeof m, k, f[i].key, server_config_str(&next, &f[i]));
            else k = srv_syslog_kvn(m, sizeof m, k, f[i].key, server_config_int(&next, &f[i]));
        }
        if (k) logsink_line(SRV_LOG_NOTICE, "config", m);
    }
    bool admin_changed = strcmp(saved.admin_password, next.admin_password) != 0;
    saved = next;
    if (admin_changed) {                                // at once, like the page's: Mumble clients get it on their next join
        snprintf(running.admin_password, sizeof running.admin_password, "%s", saved.admin_password);
        core_lock();
        if (control_core()) srv_set_admin_password(control_core(), saved.admin_password);
        core_unlock();
    }
    ESP_LOGI(TAG, "configuration saved%s", restart_needed() ? "; applies on restart" : "");
    return send_json(req, config_json(&saved));
}

// ---------------------------------------------------------------- state

static cJSON *state_json(void)
{
    const esp_app_desc_t *d = esp_app_get_description();
    const esp_partition_t *run = esp_ota_get_running_partition();
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "name", running.root);
    cJSON_AddStringToObject(root, "version", d->version);
    char built[40];
    snprintf(built, sizeof built, "%s %s", d->date, d->time);
    cJSON_AddStringToObject(root, "built", built);
    cJSON_AddStringToObject(root, "partition", run ? run->label : "?");
    cJSON_AddStringToObject(root, "board", BOARD_NAME);
    cJSON_AddNumberToObject(root, "logLines", logsink_log_lines());
    cJSON_AddStringToObject(root, "network", net_kind());
    cJSON_AddStringToObject(root, "ip", net_ip());
#if BOARD_WIFI
    cJSON_AddBoolToObject(root, "ap", net_ap_active());
    cJSON_AddStringToObject(root, "apSsid", net_ap_ssid());
#endif
    cJSON_AddNumberToObject(root, "uptime", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddNumberToObject(root, "free", heap_caps_get_free_size(MALLOC_CAP_8BIT));
    cJSON_AddNumberToObject(root, "minFree", heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT));
    cJSON_AddStringToObject(root, "fingerprint", ident->sha256_hex);
    cJSON_AddBoolToObject(root, "certFlawed", ident->flawed && !cert_next[0]);
    if (cert_next[0]) cJSON_AddStringToObject(root, "fingerprintNext", cert_next);
    char clock[40];
    cJSON_AddStringToObject(root, "clock", logsink_clock(clock, sizeof clock) ? clock : "");
    cJSON_AddNumberToObject(root, "maxUsers", running.max_users);
    cJSON_AddBoolToObject(root, "restartNeeded", restart_needed());
    cJSON_AddNumberToObject(root, "otaOpen", web_ota_seconds_left());
    cJSON_AddBoolToObject(root, "password", saved.admin_password[0] != 0);   // changes need it (but not while upload is open)
    cJSON_AddBoolToObject(root, "otaButton", BOARD_BUTTON);           // the button can open it too
#if BOARD_WIFI
    cJSON *sc = cJSON_AddArrayToObject(root, "scan");
    for (int i = 0; i < scan_n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "ssid", scan[i].ssid);
        cJSON_AddNumberToObject(o, "rssi", scan[i].rssi);
        cJSON_AddBoolToObject(o, "secure", scan[i].secure);
        cJSON_AddItemToArray(sc, o);
    }
#endif
    return root;
}

static esp_err_t get_state(httpd_req_t *req) { return send_json(req, state_json()); }

#if BOARD_WIFI
static esp_err_t post_scan(httpd_req_t *req)
{
    if (!may_change(req)) return refuse(req);
    int n = net_scan(scan, SCAN_MAX);
    scan_n = n < 0 ? 0 : n;
    return send_json(req, state_json());
}
#endif

static esp_err_t get_status(httpd_req_t *req)
{
    int cap = CONTROL_MAX_CONNS;
    srv_user_info_t *u = malloc((size_t)cap * sizeof *u);
    if (!u) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    cJSON *root = cJSON_CreateObject();
    cJSON *chans = cJSON_AddArrayToObject(root, "channels");
    core_lock();
    srv_t *s = control_core();
    int n = s ? srv_users(s, u, cap) : 0;
#if BOARD_SPEAKER
    if (s && speaker_ready()) {                       // the PA system card: the channels it plays, by id, and its volume
        cJSON *mo = cJSON_AddArrayToObject(root, "monitor");
        for (int i = 0; i < SRV_CHANNELS_MAX; i++) if (srv_monitor(s) >> i & 1) cJSON_AddItemToArray(mo, cJSON_CreateNumber(i));
        cJSON_AddNumberToObject(root, "volume", speaker_volume());
        cJSON_AddBoolToObject(root, "broadcast", srv_broadcast(s));
    }
#endif
    cJSON_AddNumberToObject(root, "channelsMax", SRV_SUBCHANNELS_MAX);           // under Lobby
    cJSON_AddBoolToObject(root, "lobbyHearsAll", running.lobby_hears_all);
    for (int i = 0; s && i < SRV_CHANNELS_MAX; i++) {                            // by id: ids have gaps once one is removed
        char path[2 * SRV_NAME_MAX];
        if (!srv_channel_path(s, (uint32_t)i, path, sizeof path)) continue;
        cJSON *co = cJSON_CreateObject();
        cJSON_AddNumberToObject(co, "id", i);
        cJSON_AddStringToObject(co, "path", path);
        const char *t = srv_channel_token(s, (uint32_t)i);
        cJSON_AddBoolToObject(co, "locked", t && t[0]);                          // the token itself only from /api/secrets
        cJSON_AddItemToArray(chans, co);
    }
    core_unlock();
    cJSON_AddNumberToObject(root, "secretsGen", secrets_gen());     // changes when /api/secrets would; outside the core's lock
    cJSON_AddNumberToObject(root, "uptime", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddNumberToObject(root, "free", heap_caps_get_free_size(MALLOC_CAP_8BIT));
    char clock[40];
    cJSON_AddStringToObject(root, "clock", logsink_clock(clock, sizeof clock) ? clock : "");
#if BOARD_WIFI
    net_antenna_t ant;
    net_antenna(&ant);
    cJSON *ao = cJSON_AddObjectToObject(root, "antenna");
    cJSON_AddStringToObject(ao, "mode", ant.mode == NET_ANT_BUILTIN ? "built-in" : ant.mode == NET_ANT_EXTERNAL ? "external" : "automatic");
    cJSON_AddStringToObject(ao, "using", ant.external ? "external" : "built-in");
    cJSON_AddNumberToObject(ao, "rssi", ant.rssi);
    if (ant.surveyed) {
        cJSON_AddNumberToObject(ao, "builtin", ant.survey_builtin);
        cJSON_AddNumberToObject(ao, "external", ant.survey_external);
    }
#endif
#if BOARD_ETHERNET
    net_eth_t e;
    net_eth(&e);
    cJSON *eo = cJSON_AddObjectToObject(root, "ethernet");
    cJSON_AddBoolToObject(eo, "link", e.link);
    cJSON_AddNumberToObject(eo, "mbps", e.mbps);
    cJSON_AddBoolToObject(eo, "full", e.full_duplex);
#endif
#if BOARD_TAILSCALE
    static ts_status_t ts;                                // the httpd task only; the login link is long
    ts_status(&ts);
    cJSON *to = cJSON_AddObjectToObject(root, "tailscale");
    cJSON_AddStringToObject(to, "state", ts.state);
    cJSON_AddBoolToObject(to, "on", ts.on);
    cJSON_AddBoolToObject(to, "refused", ts.refused);
    cJSON_AddStringToObject(to, "name", ts.name);
    cJSON_AddStringToObject(to, "address", ts.address);
    cJSON_AddBoolToObject(to, "needsLogin", ts.needs_login);   // the link itself only from /api/secrets: it would join the server to any tailnet
#endif
    cJSON *us = cJSON_AddArrayToObject(root, "users");
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "session", u[i].session);
        cJSON_AddStringToObject(o, "name", u[i].name);
        char ip[16];
        snprintf(ip, sizeof ip, "%u.%u.%u.%u", (unsigned)(u[i].addr.ip >> 24), (unsigned)(u[i].addr.ip >> 16 & 255),
                 (unsigned)(u[i].addr.ip >> 8 & 255), (unsigned)(u[i].addr.ip & 255));
        cJSON_AddStringToObject(o, "ip", ip);
        cJSON_AddStringToObject(o, "channel", u[i].channel);
        cJSON_AddBoolToObject(o, "udp", u[i].udp);
        cJSON_AddBoolToObject(o, "talking", u[i].talking);
        if (u[i].admin) cJSON_AddBoolToObject(o, "admin", true);
        cJSON_AddBoolToObject(o, "mute", u[i].self_mute);
        cJSON_AddBoolToObject(o, "deaf", u[i].self_deaf);
        cJSON_AddNumberToObject(o, "idleMs", u[i].idle_ms);
        cJSON_AddNumberToObject(o, "good", u[i].udp_good);
        cJSON_AddNumberToObject(o, "late", u[i].udp_late);
        cJSON_AddNumberToObject(o, "lost", u[i].udp_lost);
        cJSON_AddItemToArray(us, o);
    }
    free(u);
    return send_json(req, root);
}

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

// The log, oldest first: every held line after ?after=N (all of them without it).
// One chunk per line, so the 64-line ring never becomes one 15 KB allocation.
static esp_err_t get_log(httpd_req_t *req)
{
    uint32_t after = 0, first, next;
    char q[32], v[12];
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK && httpd_query_key_value(q, "after", v, sizeof v) == ESP_OK)
        after = (uint32_t)strtoul(v, NULL, 10);
    logsink_log_range(&first, &next);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    char head[64];
    snprintf(head, sizeof head, "{\"next\":%lu,\"lines\":[", (unsigned long)next);
    httpd_resp_sendstr_chunk(req, head);
    bool comma = false;
    for (uint32_t s = after + 1 > first ? after + 1 : first; s < next; s++) {
        srv_log_entry_t e;
        if (!logsink_log_get(s, &e)) continue;
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "seq", e.seq);
        char t[32] = "";
        if (e.time) { time_t tt = (time_t)e.time; struct tm tm; localtime_r(&tt, &tm); strftime(t, sizeof t, "%H:%M:%S", &tm); }
        cJSON_AddStringToObject(o, "time", t);
        cJSON_AddNumberToObject(o, "up", e.uptime_s);
        char ip[16] = "";
        if (e.from_ip) snprintf(ip, sizeof ip, "%u.%u.%u.%u", (unsigned)(e.from_ip >> 24), (unsigned)(e.from_ip >> 16 & 255),
                                (unsigned)(e.from_ip >> 8 & 255), (unsigned)(e.from_ip & 255));
        cJSON_AddStringToObject(o, "from", ip);
        cJSON_AddStringToObject(o, "line", e.text);
        char *txt = cJSON_PrintUnformatted(o);
        cJSON_Delete(o);
        if (!txt) break;
        if (comma) httpd_resp_sendstr_chunk(req, ",");
        httpd_resp_sendstr_chunk(req, txt);
        free(txt);
        comma = true;
    }
    httpd_resp_sendstr_chunk(req, "]}");
    return httpd_resp_sendstr_chunk(req, NULL);
}

// A restart asked for from the page. An image still on probation after an update
// (confirmed only after a minute with WiFi) would be treated as failed by the
// bootloader and rolled back; but this one has just served the page, so it is
// confirmed first - a restart to apply settings must not undo the update.
static esp_err_t post_restart(httpd_req_t *req)
{
    if (!may_change(req)) return refuse(req);
    ESP_LOGW(TAG, "restart requested from the page");
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGW(TAG, "confirming the new image before restarting: %s", esp_err_to_name(esp_ota_mark_app_valid_cancel_rollback()));
        logsink_line(SRV_LOG_NOTICE, "rollback", "event=\"confirmed\" by=\"restart\"");
    }
    logsink_line(SRV_LOG_NOTICE, "restart", "event=\"requested\"");
    reply_text(req, "200 OK", "Restarting. The page comes back in about ten seconds.");
    restart_soon();
    return ESP_OK;
}

// A small JSON body, whole, NUL-terminated.
static esp_err_t read_body(httpd_req_t *req, char *buf, size_t cap)
{
    if (req->content_len == 0 || req->content_len >= cap) return ESP_FAIL;
    size_t got = 0;
    while (got < req->content_len) {
        int n = httpd_req_recv(req, buf + got, req->content_len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) return ESP_FAIL;
        got += (size_t)n;
    }
    buf[got] = 0;
    return ESP_OK;
}

// The "On the air" card edits the channels while the server runs: {"add": name},
// {"rename": id, "name": name}, {"remove": id} or {"lock": id, "token": token} (an
// empty token opens it). Every client is told at once (srv_channel_*; a removed
// channel's users move to Lobby, as do a locked one's without the token), and the change is
// saved to the configuration, running and saved alike, so it asks for no restart.
// Configuration slots by id: 0 the server name, 1 Lobby, 2 + i channel i + 1.
static char *channel_slot(server_config_t *c, uint32_t id) { return id == 0 ? c->root : id == 1 ? c->lobby : c->sub[id - 2]; }
static char *token_slot(server_config_t *c, uint32_t id) { return c->sub_token[id - 2]; }   // ids 2 and up

static esp_err_t post_channel(httpd_req_t *req)
{
    if (!may_change(req)) return refuse(req);
    char body[200];
    if (read_body(req, body, sizeof body) != ESP_OK) return reply_text(req, "400 Bad Request", "Expected a channel change.");
    cJSON *in = cJSON_Parse(body);
    cJSON *add = cJSON_GetObjectItem(in, "add"), *ren = cJSON_GetObjectItem(in, "rename"),
          *rem = cJSON_GetObjectItem(in, "remove"), *nm = cJSON_GetObjectItem(in, "name"),
          *lock = cJSON_GetObjectItem(in, "lock"), *cd = cJSON_GetObjectItem(in, "token");
    enum { NONE, ADD, RENAME, REMOVE, LOCK } op = cJSON_IsString(add) ? ADD : cJSON_IsNumber(ren) && cJSON_IsString(nm) ? RENAME
                                                : cJSON_IsNumber(rem) ? REMOVE : cJSON_IsNumber(lock) && cJSON_IsString(cd) ? LOCK : NONE;
    char name[SRV_NAME_MAX] = "";                        // a longer one is refused, as the core would
    char token[SRV_TOKEN_MAX] = "";
    uint32_t id = 0;
    bool len_ok = true;
    if (op == ADD || op == RENAME) {
        const char *v = op == ADD ? add->valuestring : nm->valuestring;
        len_ok = strlen(v) < sizeof name;
        snprintf(name, sizeof name, "%s", v);
    }
    if (op == LOCK) {
        len_ok = strlen(cd->valuestring) < sizeof token;
        snprintf(token, sizeof token, "%s", cd->valuestring);
    }
    if (op == RENAME || op == REMOVE || op == LOCK) {
        int v = (op == RENAME ? ren : op == REMOVE ? rem : lock)->valueint;
        id = v < 0 || v >= SRV_CHANNELS_MAX ? SRV_CHANNELS_MAX : (uint32_t)v;
    }
    cJSON_Delete(in);
    if (op == NONE) return reply_text(req, "400 Bad Request", "Expected a channel change.");
    if (!len_ok) return reply_text(req, "400 Bad Request", op == LOCK ? "That access token is too long" : "That name is too long");

    char before[2 * SRV_NAME_MAX] = "", after[2 * SRV_NAME_MAX] = "";
    const char *why;
#if BOARD_SPEAKER
    static char pa[SPEAKER_PATHS_MAX];                    // the httpd task only
    bool pa_all = false;
#endif
    core_lock();
    srv_t *s = control_core();
    if (!s) why = "The server is not running.";
    else {
        if (op != ADD) srv_channel_path(s, id, before, sizeof before);
        why = op == ADD ? srv_channel_add(s, name, &id) : op == RENAME ? srv_channel_rename(s, id, name)
            : op == REMOVE ? srv_channel_remove(s, id) : srv_channel_set_token(s, id, token);
        if (!why && op != REMOVE) srv_channel_path(s, id, after, sizeof after);
#if BOARD_SPEAKER
        if (!why && speaker_ready()) { speaker_paths(s, pa, sizeof pa); pa_all = srv_broadcast(s); }
#endif
    }
    core_unlock();
    if (why) return reply_text(req, "400 Bad Request", why);

    char m[256];
    size_t k = srv_syslog_kv(m, sizeof m, 0, "event", op == ADD ? "added" : op == RENAME ? "renamed" : op == REMOVE ? "removed"
                                                    : token[0] ? "locked" : "opened");   // never the token itself
    if (op != ADD && op != LOCK) k = srv_syslog_kv(m, sizeof m, k, op == RENAME ? "from" : "path", before);
    if (op != REMOVE) k = srv_syslog_kv(m, sizeof m, k, op == RENAME ? "to" : "path", after);
    logsink_line(SRV_LOG_NOTICE, "channel", m);

    if (op == LOCK) {
        snprintf(token_slot(&running, id), SRV_TOKEN_MAX, "%s", token);
        snprintf(token_slot(&saved, id), SRV_TOKEN_MAX, "%s", token);
        secrets_changed++;
    } else {
        snprintf(channel_slot(&running, id), SRV_NAME_MAX, "%s", op == REMOVE ? "" : name);
        snprintf(channel_slot(&saved, id), SRV_NAME_MAX, "%s", op == REMOVE ? "" : name);
        if (op != RENAME) { token_slot(&running, id)[0] = 0; token_slot(&saved, id)[0] = 0; }   // a new or removed channel is open
    }
#if BOARD_SPEAKER
    if (speaker_ready() && (op == RENAME || op == REMOVE)) speaker_save(pa, pa_all);   // the PA system keeps channels by path
#endif
    if (config_save(&saved) != ESP_OK)
        return reply_text(req, "500 Internal Server Error", "Changed, but it could not be saved: it lasts only until the server restarts.");
    return reply_text(req, "200 OK", "Done.");
}

#if BOARD_SPEAKER
// The PA system card: {"channels": [indexes in /api/status's channels], "volume":
// 0..100, "broadcast": true|false}, any of them. Any set of channels, none to silence it. Kept in NVS
// (speaker_save) for the next boot.
static esp_err_t post_speaker(httpd_req_t *req)
{
    if (!may_change(req)) return refuse(req);
    char body[256];
    if (read_body(req, body, sizeof body) != ESP_OK) return reply_text(req, "400 Bad Request", "Expected channels, a volume or broadcast.");
    if (!speaker_ready()) return reply_text(req, "503 Service Unavailable", "The speaker is not working.");
    cJSON *in = cJSON_Parse(body);
    cJSON *chs = cJSON_GetObjectItem(in, "channels"), *vol = cJSON_GetObjectItem(in, "volume"), *all = cJSON_GetObjectItem(in, "broadcast");
    bool ok = cJSON_IsObject(in) && (chs || vol || all) && (!chs || cJSON_IsArray(chs)) && (!vol || cJSON_IsNumber(vol)) &&
              (!all || cJSON_IsBool(all));
    uint32_t want = 0;
    cJSON *c;
    if (ok && chs) cJSON_ArrayForEach(c, chs) {
        if (!cJSON_IsNumber(c) || c->valueint < 0 || c->valueint >= SRV_CHANNELS_MAX) { ok = false; break; }
        want |= 1u << c->valueint;
    }
    int v = vol ? vol->valueint : -1;
    int want_all = all ? cJSON_IsTrue(all) : -1;
    cJSON_Delete(in);
    if (!ok) return reply_text(req, "400 Bad Request", "Expected channels, a volume or broadcast.");

    bool vol_changed = v >= 0 && v != speaker_volume();
    if (vol_changed) {
        speaker_set_volume(v);
        char m[48];
        snprintf(m, sizeof m, "event=\"volume\" volume=%d", speaker_volume());
        logsink_line(SRV_LOG_INFO, "pa", m);
    }
    static char paths[SPEAKER_PATHS_MAX];             // the httpd task only
    uint32_t was = 0, now = 0;
    bool all_was = false, all_now = false;
    core_lock();
    srv_t *s = control_core();
    if (s) {
        was = srv_monitor(s);
        all_was = srv_broadcast(s);
        if (chs) srv_set_monitor(s, want);
        if (want_all >= 0) srv_set_broadcast(s, want_all);
        now = srv_monitor(s);
        all_now = srv_broadcast(s);
        speaker_paths(s, paths, sizeof paths);
    }
    core_unlock();
    if (!s) return reply_text(req, "503 Service Unavailable", "The server is not running.");
    if (now != was) {
        speaker_play(now != 0);
        static char m[SPEAKER_PATHS_MAX + 32];
        if (now) {
            snprintf(m, sizeof m, "event=\"on\" channels=\"%s\"", paths);
            for (char *p = m; (p = strchr(p, '\n')); ) *p++ = ',';
        } else snprintf(m, sizeof m, "event=\"off\"");
        logsink_line(SRV_LOG_NOTICE, "pa", m);
    }
    if (all_now != all_was) logsink_line(SRV_LOG_NOTICE, "pa", all_now ? "event=\"broadcast\" broadcast=\"on\"" : "event=\"broadcast\" broadcast=\"off\"");
    if (vol_changed || now != was || all_now != all_was) speaker_save(paths, all_now);    // flash: outside the core's lock
    return reply_text(req, "200 OK", "Done.");
}
#endif

// ---------------------------------------------------------------- certificate

// A new certificate for the same key (tls_identity_reissue), in use after the
// restart; stations that pinned the old one must pin the new one.
static esp_err_t post_certificate(httpd_req_t *req)
{
    if (!may_change(req)) return refuse(req);
    char next[65];
    if (tls_identity_reissue(ident, next) != ESP_OK)
        return reply_text(req, "500 Internal Server Error", "The new certificate could not be made or stored.");
    memcpy(cert_next, next, sizeof cert_next);
    logsink_line(SRV_LOG_NOTICE, "certificate", "event=\"reissued\" by=\"page\"");
    return send_json(req, state_json());
}

// ---------------------------------------------------------------- firmware

// Firmware upload is open only for someone at the server: physical presence,
// instead of signed images, is what keeps a stranger on the network (or the
// tailnet) from replacing the firmware. Powering the server on or pressing its
// reset button opens upload for WEB_OTA_OPEN_S, and so does holding the XIAO's
// button. A restart from this page, after an update or
// after a crash does not open it, so nothing reachable over the network can.
static volatile int64_t ota_open_until_us;

void web_ota_open(int seconds)
{
    int64_t until = esp_timer_get_time() + (int64_t)seconds * 1000000;
    if (until > ota_open_until_us) ota_open_until_us = until;
}

int web_ota_seconds_left(void)
{
    int64_t left = ota_open_until_us - esp_timer_get_time();
    return left > 0 ? (int)((left + 999999) / 1000000) : 0;
}

void web_ota_open_at_boot(void)
{
    esp_reset_reason_t r = esp_reset_reason();
    const char *why = NULL;                             // a reset someone at the board caused
    switch (r) {
    case ESP_RST_POWERON: why = "power on or the reset button"; break;
    case ESP_RST_EXT:     why = "the reset pin"; break;
    case ESP_RST_USB:     why = "a reset over USB"; break;
    case ESP_RST_JTAG:    why = "a reset over JTAG"; break;
    default: break;
    }
    char m[160];
    if (why) {
        int64_t until = (int64_t)WEB_OTA_OPEN_S * 1000000;              // counted from boot
        if (until > ota_open_until_us) ota_open_until_us = until;
        snprintf(m, sizeof m, "event=\"open\" by=\"%s\" seconds=%d", why, web_ota_seconds_left());
        ESP_LOGW("ota", "%s", m);                       // the console, the page's log and syslog
    } else {
        snprintf(m, sizeof m, "event=\"closed\" reset=\"%s\"", r == ESP_RST_SW ? "restarted by the server" :
                 r == ESP_RST_PANIC ? "crash" : r == ESP_RST_BROWNOUT ? "brownout" :
                 (r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT) ? "watchdog" : "other");
        ESP_LOGI("ota", "%s", m);
    }
}

static esp_err_t post_image(httpd_req_t *req)
{
    if (!web_ota_seconds_left()) {
        logsink_line(SRV_LOG_WARNING, "ota", "event=\"refused\" reason=\"upload is closed\"");
        return reply_text(req, "403 Forbidden", BOARD_BUTTON
            ? "Firmware upload is closed. Unplug the server and plug it back in (or press its reset button), or hold its "
              "button for 3 seconds (its light flashes), then upload within 10 minutes."
            : "Firmware upload is closed. Unplug the server and plug it back in (or press its reset button), then upload "
              "within 10 minutes. Restarting it from this page does not open upload.");
    }
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) return reply_text(req, "500 Internal Server Error", "This server has nowhere to put new firmware.");
    char msg[200];
    if (req->content_len == 0 || req->content_len > part->size)
        return reply_text(req, "400 Bad Request", "Rejected: that file is too large to be this server's firmware.");
    uint8_t *buf = malloc(OTA_CHUNK);
    if (!buf) return reply_text(req, "500 Internal Server Error", "The server is short of memory; try again in a moment.");

    ESP_LOGW(TAG, "receiving %u bytes into %s (voice may stutter while flash is written)", (unsigned)req->content_len, part->label);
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
    if (err == ESP_OK) err = esp_ota_end(h);            // header, chip, checksum and SHA-256
    else if (h) esp_ota_abort(h);
    if (err == ESP_OK) err = esp_ota_set_boot_partition(part);
    free(buf);
    if (err != ESP_OK) {
        const char *why = err == ESP_ERR_OTA_VALIDATE_FAILED ? "it is not firmware for this server, or the file is damaged"
                                                             : "the upload did not complete";
        ESP_LOGE(TAG, "update failed: %s (%s)", why, esp_err_to_name(err));
        { char m[200]; size_t k = srv_syslog_kv(m, sizeof m, 0, "event", "rejected"); srv_syslog_kv(m, sizeof m, k, "reason", why);
          logsink_line(SRV_LOG_WARNING, "ota", m); }
        snprintf(msg, sizeof msg, "Rejected: %s. The running firmware is unchanged.", why);
        return reply_text(req, "400 Bad Request", msg);
    }
    esp_app_desc_t d;
    const char *ver = esp_ota_get_partition_description(part, &d) == ESP_OK ? d.version : "?";
    ota_open_until_us = 0;                              // one upload per opening
    snprintf(msg, sizeof msg, "Firmware %s received. The server restarts into it now; if it cannot reach the network "
             "within 5 minutes it goes back to the version it was running.", ver);
    ESP_LOGW(TAG, "%s", msg);
    { char m[160]; size_t k = srv_syslog_kv(m, sizeof m, 0, "event", "written"); srv_syslog_kv(m, sizeof m, k, "version", ver);
      logsink_line(SRV_LOG_NOTICE, "ota", m); }
    reply_text(req, "200 OK", msg);
    restart_soon();
    return ESP_OK;
}

static esp_err_t get_redirect_root(httpd_req_t *req)
{
    httpd_resp_set_status(req, "303 See Other");
    httpd_resp_set_hdr(req, "Location", "/");
    return httpd_resp_send(req, NULL, 0);
}

// ---------------------------------------------------------------- entry point

esp_err_t web_start(const tls_identity_t *id, const server_config_t *run, uint16_t max_users_limit)
{
    ident = id;
    running = *run;
    limit = max_users_limit;
    config_load(&saved, max_users_limit);
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_open_sockets = 3;
    cfg.lru_purge_enable = true;
    cfg.stack_size = 8192;              // esp_ota_end verifies an RSA signature on this stack
    cfg.max_uri_handlers = 20;          // 17 in use on the XIAO, 18 on the P4-ETH
    httpd_handle_t h;
    esp_err_t err = httpd_start(&h, &cfg);
    if (err != ESP_OK) { ESP_LOGE(TAG, "httpd_start: %s", esp_err_to_name(err)); return err; }
    static const httpd_uri_t uris[] = {
        { .uri = "/",            .method = HTTP_GET,  .handler = get_index },
        { .uri = "/logo.jpg",    .method = HTTP_GET,  .handler = get_logo },
        { .uri = "/api/schema",  .method = HTTP_GET,  .handler = get_schema },
        { .uri = "/api/config",  .method = HTTP_GET,  .handler = get_config },
        { .uri = "/api/config",  .method = HTTP_POST, .handler = post_config },
        { .uri = "/api/state",   .method = HTTP_GET,  .handler = get_state },
        { .uri = "/api/status",  .method = HTTP_GET,  .handler = get_status },
        { .uri = "/api/heap",    .method = HTTP_GET,  .handler = get_heap },
        { .uri = "/api/log",     .method = HTTP_GET,  .handler = get_log },
        { .uri = "/api/restart", .method = HTTP_POST, .handler = post_restart },
        { .uri = "/api/certificate", .method = HTTP_POST, .handler = post_certificate },
        { .uri = "/api/channel", .method = HTTP_POST, .handler = post_channel },
        { .uri = "/api/unlock",  .method = HTTP_POST, .handler = post_unlock },
        { .uri = "/api/secrets", .method = HTTP_POST, .handler = post_secrets },
        { .uri = "/ota",         .method = HTTP_POST, .handler = post_image },
        { .uri = "/ota",         .method = HTTP_GET,  .handler = get_redirect_root },
    };
    for (size_t i = 0; i < sizeof uris / sizeof uris[0]; i++) httpd_register_uri_handler(h, &uris[i]);
#if BOARD_WIFI
    static const httpd_uri_t scan_uri = { .uri = "/api/scan", .method = HTTP_POST, .handler = post_scan };
    httpd_register_uri_handler(h, &scan_uri);
#endif
#if BOARD_SPEAKER
    static const httpd_uri_t speaker_uri = { .uri = "/api/speaker", .method = HTTP_POST, .handler = post_speaker };
    httpd_register_uri_handler(h, &speaker_uri);
#endif
#if BOARD_TAILSCALE
    static const httpd_uri_t forget_uri = { .uri = "/api/tailscale/forget", .method = HTTP_POST, .handler = post_tailscale_forget };
    httpd_register_uri_handler(h, &forget_uri);
#endif
    ESP_LOGI(TAG, "page on port %d", cfg.server_port);
    return ESP_OK;
}
