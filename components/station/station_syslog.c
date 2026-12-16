#include "station_syslog.h"
#include "contracts/station_config.h"
#include "contracts/station_schema.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FACILITY_LOCAL0 16
#define CLOCK_VALID_AFTER 1577836800   // 2020-01-01: anything earlier is the epoch boot default

static size_t put(char *msg, size_t cap, size_t len, const char *s)
{
    while (*s && len + 1 < cap) msg[len++] = *s++;
    if (cap) msg[len < cap ? len : cap - 1] = 0;
    return len;
}

size_t station_syslog_kv(char *msg, size_t cap, size_t len, const char *key, const char *value)
{
    if (len && len + 1 < cap) msg[len++] = ' ';
    len = put(msg, cap, len, key);
    len = put(msg, cap, len, "=\"");
    for (const char *p = value ? value : ""; *p && len + 2 < cap; p++) {
        if (*p == '"' || *p == '\\') msg[len++] = '\\';
        msg[len++] = (*p >= 32 && *p != 127) ? *p : '?';
    }
    return put(msg, cap, len, "\"");
}

size_t station_syslog_kvn(char *msg, size_t cap, size_t len, const char *key, long value)
{
    char num[24];
    snprintf(num, sizeof num, "%ld", value);
    if (len && len + 1 < cap) msg[len++] = ' ';
    len = put(msg, cap, len, key);
    len = put(msg, cap, len, "=");
    return put(msg, cap, len, num);
}

size_t station_syslog_line(char *out, size_t cap, const station_snapshot_t *snap, const station_syslog_ctx_t *ctx,
                           int severity, const char *msgid, const char *msg)
{
    char host[32] = "-", ts[24] = "-";
    const char *name = snap->config.name;
    if (name[0]) {
        size_t n = 0;
        for (const char *p = name; *p && n + 1 < sizeof host; p++) host[n++] = (*p > 32 && *p < 127) ? *p : '-';
        host[n] = 0;
    }
    if (ctx->now >= CLOCK_VALID_AFTER) {
        struct tm tm;
        gmtime_r(&ctx->now, &tm);
        strftime(ts, sizeof ts, "%Y-%m-%dT%H:%M:%SZ", &tm);
    }
    int n = snprintf(out, cap, "<%d>1 %s %s %s - %s - %s", FACILITY_LOCAL0 * 8 + severity, ts, host,
                     ctx->app ? ctx->app : "-", msgid, msg);
    return n < 0 ? 0 : (size_t)n < cap ? (size_t)n : cap - 1;
}

bool station_syslog_dest(const station_config_t *c, const char *server_addr, char *host, size_t cap, uint16_t *port)
{
    const char *h = c->syslog_to == STATION_SYSLOG_ADDRESS ? c->syslog_host
                  : c->syslog_to == STATION_SYSLOG_SERVER && server_addr ? server_addr : "";
    *port = c->syslog_to == STATION_SYSLOG_SERVER ? STATION_SYSLOG_SERVER_PORT : c->syslog_port;
    snprintf(host, cap, "%s", h);
    return h[0] && *port;
}

static const char *state_name(station_state_t s)
{
    switch (s) {
    case STATION_STATE_BOOT: return "boot";                     case STATION_STATE_UNCONFIGURED: return "unconfigured";
    case STATION_STATE_WIFI_CONNECTING: return "wifi_connecting"; case STATION_STATE_WIFI_FAILED: return "wifi_failed";
    case STATION_STATE_CONNECTING: return "connecting";         case STATION_STATE_READY: return "ready";
    case STATION_STATE_BACKOFF: return "backoff";               case STATION_STATE_UPDATE: return "remote_config";
    }
    return "?";
}

size_t station_syslog_event(char *out, size_t cap, const station_evt_t *ev, const station_snapshot_t *snap,
                            const station_syslog_ctx_t *ctx)
{
    char msg[256];
    size_t n = 0;
    int sev = SYSLOG_INFO;
    const char *id;
    int b = ev->arg >= 0 && ev->arg < STATION_BUTTONS ? (int)ev->arg : 0;
    switch (ev->kind) {
    case STATION_EVT_STATE_CHANGED:
        id = "state";
        sev = ev->state == STATION_STATE_WIFI_FAILED || ev->state == STATION_STATE_BACKOFF ? SYSLOG_WARNING : SYSLOG_NOTICE;
        n = station_syslog_kv(msg, sizeof msg, n, "state", state_name(ev->state));
        if (snap->reason[0]) n = station_syslog_kv(msg, sizeof msg, n, "reason", snap->reason);
        if (snap->wifi_connected) n = station_syslog_kv(msg, sizeof msg, n, "ip", snap->ip);
        break;
    case STATION_EVT_JOINING:
    case STATION_EVT_JOINED:
    case STATION_EVT_JOIN_DENIED:
        id = "join";
        sev = ev->kind == STATION_EVT_JOIN_DENIED ? SYSLOG_WARNING : SYSLOG_INFO;
        n = station_syslog_kv(msg, sizeof msg, n, "event", ev->kind == STATION_EVT_JOINING ? "joining" : ev->kind == STATION_EVT_JOINED ? "joined" : "join_denied");
        n = station_syslog_kvn(msg, sizeof msg, n, "button", b + 1);
        n = station_syslog_kv(msg, sizeof msg, n, "channel", snap->config.buttons[b].channel);
        break;
    case STATION_EVT_TRANSMITTING:
        id = "ptt";
        n = station_syslog_kv(msg, sizeof msg, n, "event", ev->arg ? "tx_start" : "tx_stop");
        if (snap->joined >= 0 && snap->joined < STATION_BUTTONS)
            n = station_syslog_kv(msg, sizeof msg, n, "channel", snap->config.buttons[snap->joined].channel);
        break;
    case STATION_EVT_TALKER_CHANGED:
        id = "talker";
        n = station_syslog_kv(msg, sizeof msg, n, "event", snap->talker_name[0] ? "talker_start" : "talker_stop");
        if (snap->talker_name[0]) n = station_syslog_kv(msg, sizeof msg, n, "name", snap->talker_name);
        break;
    case STATION_EVT_ERROR:
        id = "error";
        sev = SYSLOG_ERR;
        n = station_syslog_kvn(msg, sizeof msg, n, "code", ev->arg);
        if (snap->reason[0]) n = station_syslog_kv(msg, sizeof msg, n, "reason", snap->reason);
        break;
    default:
        return 0;                                            // status ticks, scans, channel lists, config opens
    }
    (void)n;
    return station_syslog_line(out, cap, snap, ctx, sev, id, msg);
}

size_t station_syslog_config(char *out, size_t cap, const station_config_t *old, const station_config_t *new,
                             const station_snapshot_t *snap, const station_syslog_ctx_t *ctx)
{
    char msg[400];
    size_t n = 0, nf = 0;
    const station_schema_t *sc = station_schema(&nf);
    for (size_t i = 0; i < nf; i++) {
        int count = sc[i].per_button ? STATION_BUTTONS : 1;
        for (int b = 0; b < count; b++) {
            if (sc[i].kind == STATION_KIND_TOKENS) {             // how many, never the codes; compared in place, the list is long
                if (strcmp(old->access_tokens, new->access_tokens)) n = station_syslog_kvn(msg, sizeof msg, n, sc[i].key, station_tokens_count(new->access_tokens));
                continue;
            }
            char a[96], c[96], key[24];                          // every other field fits
            station_config_get_field(old, sc[i].field, b, a, sizeof a);
            station_config_get_field(new, sc[i].field, b, c, sizeof c);
            if (!strcmp(a, c)) continue;
            if (sc[i].per_button) snprintf(key, sizeof key, "b%d_%s", b + 1, sc[i].key); else snprintf(key, sizeof key, "%s", sc[i].key);
            if (sc[i].kind == STATION_KIND_PASSWORD) n = station_syslog_kv(msg, sizeof msg, n, key, "***");
            else if (sc[i].kind == STATION_KIND_CHOICE && atoi(c) >= 0 && atoi(c) < sc[i].n_choices) n = station_syslog_kv(msg, sizeof msg, n, key, sc[i].choices[atoi(c)]);
            else if (station_kind_numeric(sc[i].kind))
                n = station_syslog_kvn(msg, sizeof msg, n, key, atol(c));
            else n = station_syslog_kv(msg, sizeof msg, n, key, c);
        }
    }
    if (n == 0) return 0;
    return station_syslog_line(out, cap, snap, ctx, SYSLOG_NOTICE, "config", msg);
}
