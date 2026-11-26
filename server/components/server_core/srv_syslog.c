#include "server_core/srv_syslog.h"

#include <stdio.h>
#include <string.h>

#define APP "ntrak-server"

size_t srv_syslog_kv(char *msg, size_t cap, size_t len, const char *key, const char *value)
{
    if (len >= cap) return len;
    const char *v = value ? value : "";
    size_t need = (len ? 1 : 0) + strlen(key) + 3;          // [space] key = " ... "
    for (const char *c = v; *c; c++) need += (*c == '"' || *c == '\\' || *c == ']') ? 2 : 1;
    if (len + need + 1 > cap) { msg[len] = 0; return len; } // left out whole, never cut mid-value
    size_t o = len + (size_t)snprintf(msg + len, cap - len, "%s%s=\"", len ? " " : "", key);
    for (; *v; v++) {
        if (*v == '"' || *v == '\\' || *v == ']') msg[o++] = '\\';
        msg[o++] = *v;
    }
    msg[o++] = '"';
    msg[o] = 0;
    return o;
}

size_t srv_syslog_kvn(char *msg, size_t cap, size_t len, const char *key, long value)
{
    if (len >= cap) return len;
    int w = snprintf(msg + len, cap - len, "%s%s=%ld", len ? " " : "", key, value);
    if (w < 0 || (size_t)w >= cap - len) { msg[len] = 0; return len; }
    return len + (size_t)w;
}

size_t srv_syslog_line(char *out, size_t cap, int severity, const char *host, const char *app,
                       time_t now, const char *msgid, const char *msg)
{
    char ts[32] = "-";
    if (now >= 1577836800) {                            // 2020-01-01: anything earlier is an unset clock
        struct tm tm;
        gmtime_r(&now, &tm);
        strftime(ts, sizeof ts, "%Y-%m-%dT%H:%M:%SZ", &tm);
    }
    char h[48];
    size_t k = 0;
    for (const char *p = host ? host : ""; *p && k + 1 < sizeof h; p++) {
        unsigned char c = (unsigned char)*p;
        h[k++] = c == ' ' ? '-' : (c > 32 && c < 127 ? (char)c : '_');
    }
    if (!k) h[k++] = '-';
    h[k] = 0;
    int w = snprintf(out, cap, "<%d>1 %s %s %s - %s - %s", 16 * 8 + severity, ts, h, app ? app : APP,
                     msgid && msgid[0] ? msgid : "-", msg ? msg : "");
    if (w < 0) return 0;
    return (size_t)w < cap ? (size_t)w : cap - 1;
}

size_t srv_syslog_event(char *out, size_t cap, const srv_event_t *ev, const char *host, time_t now)
{
    static const char *const id[] = { "join", "leave", "move", "talk", "talk" };
    char m[256];
    size_t n = 0;
    if (ev->kind == SRV_EVT_TALK_START || ev->kind == SRV_EVT_TALK_STOP)
        n = srv_syslog_kv(m, sizeof m, n, "event", ev->kind == SRV_EVT_TALK_START ? "start" : "stop");
    n = srv_syslog_kv(m, sizeof m, n, "user", ev->name);
    n = srv_syslog_kvn(m, sizeof m, n, "session", (long)ev->session);
    if (ev->channel && ev->channel[0]) n = srv_syslog_kv(m, sizeof m, n, "channel", ev->channel);
    if (ev->kind == SRV_EVT_LEAVE && ev->reason) n = srv_syslog_kv(m, sizeof m, n, "reason", ev->reason);
    (void)n;
    int sev = ev->kind == SRV_EVT_TALK_START || ev->kind == SRV_EVT_TALK_STOP ? SRV_LOG_INFO : SRV_LOG_NOTICE;
    return srv_syslog_line(out, cap, sev, host, APP, now, id[ev->kind], m);
}
