#include "contracts/station_config.h"
#include <stdio.h>
#include <string.h>

static void put(char *dst, size_t cap, const char *src) { snprintf(dst, cap, "%s", src ? src : ""); }

bool station_config_set_field(station_config_t *c, int field, int index, const char *str, int32_t arg)
{
    int i = index >= 0 && index < STATION_BUTTONS ? index : 0;
    switch (field) {
    case STATION_FIELD_WIFI_SSID:      put(c->wifi_ssid, sizeof c->wifi_ssid, str); return true;
    case STATION_FIELD_WIFI_PSK:       put(c->wifi_psk, sizeof c->wifi_psk, str); return true;
    case STATION_FIELD_NAME:           put(c->name, sizeof c->name, str); return true;
    case STATION_FIELD_HOST:           put(c->host, sizeof c->host, str); return true;
    case STATION_FIELD_PORT:           c->port = (uint16_t)arg; return true;
    case STATION_FIELD_CERT_FP:        put(c->cert_fp, sizeof c->cert_fp, str); return true;
    case STATION_FIELD_BUTTON_LABEL:   put(c->buttons[i].label, sizeof c->buttons[i].label, str); return true;
    case STATION_FIELD_BUTTON_CHANNEL: put(c->buttons[i].channel, sizeof c->buttons[i].channel, str); return true;
    case STATION_FIELD_BUTTON_COLOR:   c->buttons[i].color = (uint8_t)arg; return true;
    case STATION_FIELD_BITRATE:        c->bitrate = (uint32_t)arg; return true;
    case STATION_FIELD_INITIAL_VOLUME: c->initial_volume = (uint8_t)(arg < 0 ? 0 : arg > 100 ? 100 : arg); return true;
    case STATION_FIELD_SIDETONE:       c->sidetone_db = (int8_t)(arg < -60 ? -60 : arg > 0 ? 0 : arg); return true;
    case STATION_FIELD_PTT_MODE:       c->ptt_mode = arg == STATION_PTT_MOMENTARY ? STATION_PTT_MOMENTARY : STATION_PTT_LATCHING; return true;
    case STATION_FIELD_ECHO_CANCEL:    c->echo_cancel = arg != 0; return true;
    case STATION_FIELD_NTP_SERVER:     put(c->ntp_server, sizeof c->ntp_server, str); return true;
    case STATION_FIELD_TIMEZONE:       put(c->timezone, sizeof c->timezone, str); return true;
    case STATION_FIELD_SYSLOG_TO:      c->syslog_to = (uint8_t)(arg == STATION_SYSLOG_SERVER || arg == STATION_SYSLOG_ADDRESS ? arg : STATION_SYSLOG_OFF); return true;
    case STATION_FIELD_SYSLOG_HOST:    put(c->syslog_host, sizeof c->syslog_host, str); return true;
    case STATION_FIELD_SYSLOG_PORT:    c->syslog_port = (uint16_t)arg; return true;
    case STATION_FIELD_LED_BRIGHTNESS: c->led_brightness = (uint8_t)(arg < 0 ? 0 : arg > 100 ? 100 : arg); return true;
    case STATION_FIELD_GATE:           c->gate = arg != 0; return true;
    case STATION_FIELD_GATE_LEVEL:     c->gate_level_dbfs = (int8_t)(arg < -70 ? -70 : arg > -20 ? -20 : arg); return true;
    case STATION_FIELD_GATE_ATTACK:    c->gate_attack_ms = (uint16_t)(arg < 1 ? 1 : arg > 50 ? 50 : arg); return true;
    case STATION_FIELD_GATE_HOLD:      c->gate_hold_ms = (uint16_t)(arg < 0 ? 0 : arg > 2000 ? 2000 : arg); return true;
    case STATION_FIELD_GATE_RELEASE:   c->gate_release_ms = (uint16_t)(arg < 10 ? 10 : arg > 2000 ? 2000 : arg); return true;
    case STATION_FIELD_ACCESS_TOKENS:  station_tokens_normalize(c->access_tokens, sizeof c->access_tokens, str ? str : ""); return true;
    case STATION_FIELD_COUNT:          break;
    }
    return false;
}

bool station_config_get_field(const station_config_t *c, int field, int index, char *out, size_t cap)
{
    int i = index >= 0 && index < STATION_BUTTONS ? index : 0;
    switch (field) {
    case STATION_FIELD_WIFI_SSID:      snprintf(out, cap, "%s", c->wifi_ssid); return true;
    case STATION_FIELD_WIFI_PSK:       snprintf(out, cap, "%s", c->wifi_psk); return true;
    case STATION_FIELD_NAME:           snprintf(out, cap, "%s", c->name); return true;
    case STATION_FIELD_HOST:           snprintf(out, cap, "%s", c->host); return true;
    case STATION_FIELD_PORT:           snprintf(out, cap, "%u", c->port); return true;
    case STATION_FIELD_CERT_FP:        snprintf(out, cap, "%s", c->cert_fp); return true;
    case STATION_FIELD_BUTTON_LABEL:   snprintf(out, cap, "%s", c->buttons[i].label); return true;
    case STATION_FIELD_BUTTON_CHANNEL: snprintf(out, cap, "%s", c->buttons[i].channel); return true;
    case STATION_FIELD_BUTTON_COLOR:   snprintf(out, cap, "%u", c->buttons[i].color); return true;
    case STATION_FIELD_BITRATE:        snprintf(out, cap, "%u", (unsigned)c->bitrate); return true;
    case STATION_FIELD_INITIAL_VOLUME: snprintf(out, cap, "%u", c->initial_volume); return true;
    case STATION_FIELD_SIDETONE:       snprintf(out, cap, "%d", c->sidetone_db); return true;
    case STATION_FIELD_PTT_MODE:       snprintf(out, cap, "%u", c->ptt_mode); return true;
    case STATION_FIELD_ECHO_CANCEL:    snprintf(out, cap, "%u", c->echo_cancel); return true;
    case STATION_FIELD_NTP_SERVER:     snprintf(out, cap, "%s", c->ntp_server); return true;
    case STATION_FIELD_TIMEZONE:       snprintf(out, cap, "%s", c->timezone); return true;
    case STATION_FIELD_SYSLOG_TO:      snprintf(out, cap, "%u", c->syslog_to); return true;
    case STATION_FIELD_SYSLOG_HOST:    snprintf(out, cap, "%s", c->syslog_host); return true;
    case STATION_FIELD_SYSLOG_PORT:    snprintf(out, cap, "%u", c->syslog_port); return true;
    case STATION_FIELD_LED_BRIGHTNESS: snprintf(out, cap, "%u", c->led_brightness); return true;
    case STATION_FIELD_GATE:           snprintf(out, cap, "%u", c->gate); return true;
    case STATION_FIELD_GATE_LEVEL:     snprintf(out, cap, "%d", c->gate_level_dbfs); return true;
    case STATION_FIELD_GATE_ATTACK:    snprintf(out, cap, "%u", c->gate_attack_ms); return true;
    case STATION_FIELD_GATE_HOLD:      snprintf(out, cap, "%u", c->gate_hold_ms); return true;
    case STATION_FIELD_GATE_RELEASE:   snprintf(out, cap, "%u", c->gate_release_ms); return true;
    case STATION_FIELD_ACCESS_TOKENS:  snprintf(out, cap, "%s", c->access_tokens); return true;
    case STATION_FIELD_COUNT:          break;
    }
    if (cap) out[0] = 0;
    return false;
}

// ---------------------------------------------------------------- access tokens

// The entry starting at p, trimmed: its start and length; returns where the next one starts, or NULL.
static const char *entry(const char *p, const char **start, size_t *len)
{
    const char *end = strchr(p, ',');
    const char *e = end ? end : p + strlen(p);
    while (p < e && (*p == ' ' || *p == '\t')) p++;
    while (e > p && (e[-1] == ' ' || e[-1] == '\t')) e--;
    *start = p;
    *len = (size_t)(e - p);
    return end ? end + 1 : NULL;
}

static bool has(const char *list, const char *s, size_t len)
{
    for (const char *p = list; p && *p; ) {
        const char *st; size_t l;
        p = entry(p, &st, &l);
        if (l == len && !memcmp(st, s, len)) return true;
    }
    return false;
}

void station_tokens_normalize(char *dst, size_t cap, const char *src)
{
    char out[STATION_TOKENS_LIST] = "";
    size_t n = 0;
    int count = 0;
    for (const char *p = src ? src : ""; p && *p && count < STATION_TOKENS_MAX; ) {
        const char *st; size_t l;
        p = entry(p, &st, &l);
        if (l == 0 || l > STATION_TOKEN_LEN || has(out, st, l)) continue;
        if (n + (n ? 1 : 0) + l >= sizeof out) break;
        if (n) out[n++] = ',';
        memcpy(out + n, st, l);
        out[n += l] = 0;
        count++;
    }
    put(dst, cap, out);
}

int station_tokens_count(const char *list)
{
    int n = 0;
    for (const char *p = list; p && *p; n++) { const char *st; size_t l; p = entry(p, &st, &l); }
    return n;
}

bool station_tokens_get(const char *list, int i, char *out, size_t cap)
{
    int k = 0;
    for (const char *p = list; p && *p; k++) {
        const char *st; size_t l;
        p = entry(p, &st, &l);
        if (k == i) { snprintf(out, cap, "%.*s", (int)l, st); return true; }
    }
    if (cap) out[0] = 0;
    return false;
}

bool station_tokens_add(char *list, size_t cap, const char *token)
{
    const char *st; size_t l;
    if (!token || strchr(token, ',')) return false;
    entry(token, &st, &l);
    if (l == 0 || l > STATION_TOKEN_LEN || has(list, st, l) || station_tokens_count(list) >= STATION_TOKENS_MAX) return false;
    size_t n = strlen(list);
    if (n + (n ? 1 : 0) + l >= cap) return false;
    snprintf(list + n, cap - n, "%s%.*s", n ? "," : "", (int)l, st);
    return true;
}

bool station_tokens_remove(char *list, size_t cap, int i)
{
    char out[STATION_TOKENS_LIST] = "";
    size_t n = 0;
    int k = 0;
    bool found = false;
    for (const char *p = list; p && *p; k++) {
        const char *st; size_t l;
        p = entry(p, &st, &l);
        if (k == i) { found = true; continue; }
        if (n + (n ? 1 : 0) + l >= sizeof out) break;
        if (n) out[n++] = ',';
        memcpy(out + n, st, l);
        out[n += l] = 0;
    }
    if (found) put(list, cap, out);
    return found;
}
