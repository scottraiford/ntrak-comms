#include "station_web_api.h"
#include "contracts/station_config.h"
#include "contracts/station_schema.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool kind_is_number(station_kind_t k) { return station_kind_numeric(k); }

static const char *kind_name(station_kind_t k)
{
    switch (k) {
    case STATION_KIND_TEXT: return "text";       case STATION_KIND_PASSWORD: return "password";
    case STATION_KIND_NUMBER: return "number";   case STATION_KIND_SSID: return "ssid";
    case STATION_KIND_CHANNEL: return "channel"; case STATION_KIND_PALETTE: return "palette";
    case STATION_KIND_DB: return "db";
    case STATION_KIND_CHOICE: return "choice";   case STATION_KIND_SLIDER: return "slider";
    case STATION_KIND_TOKENS: return "tokens";
    }
    return "text";
}

static char *finish(cJSON *root)
{
    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return text;
}

char *station_web_schema_json(void)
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
            if (sc[i].unit) cJSON_AddStringToObject(fo, "unit", sc[i].unit);
            if (sc[i].n_choices) {
                cJSON *ch = cJSON_AddArrayToObject(fo, "choices");
                for (int k = 0; k < sc[i].n_choices; k++) cJSON_AddItemToArray(ch, cJSON_CreateString(sc[i].choices[k]));
            }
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
    return finish(root);
}

static cJSON *config_value(const station_config_t *cfg, const station_schema_t *f, int index)
{
    char v[STATION_STR_MAX];
    station_config_get_field(cfg, f->field, index, v, sizeof v);
    return kind_is_number(f->kind) ? cJSON_CreateNumber(atoi(v)) : cJSON_CreateString(v);
}

char *station_web_config_json(const station_snapshot_t *s)
{
    cJSON *root = cJSON_CreateObject();
    size_t nf = 0;
    const station_schema_t *sc = station_schema(&nf);
    for (size_t i = 0; i < nf; i++) {
        if (!sc[i].per_button) { cJSON_AddItemToObject(root, sc[i].key, config_value(&s->config, &sc[i], 0)); continue; }
        cJSON *arr = cJSON_AddArrayToObject(root, sc[i].key);
        for (int b = 0; b < STATION_BUTTONS; b++) cJSON_AddItemToArray(arr, config_value(&s->config, &sc[i], b));
    }
    return finish(root);
}

char *station_web_state_json(const station_snapshot_t *s, const station_web_io_t *io)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "name", s->config.name);
    cJSON_AddStringToObject(root, "ip", s->ip);
    cJSON_AddStringToObject(root, "version", io->version ? io->version : "");
    cJSON_AddStringToObject(root, "built", io->built ? io->built : "");
    cJSON_AddStringToObject(root, "partition", io->partition ? io->partition : "");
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
    return finish(root);
}

// A whole form is up to 25 commands in one burst, more than any queue holds;
// the station task drains it within milliseconds, so a full queue is waited on.
static bool send_retry(const station_web_io_t *io, const station_cmd_t *cmd)
{
    for (int tries = 0; tries < 100; tries++) {
        if (io->send(io->ctx, cmd)) return true;
        io->sleep_ms(10);
    }
    return false;
}

// One SET_FIELD per value the body carries; absent keys are left alone.
static int apply_value(const station_web_io_t *io, const station_schema_t *f, int index, const cJSON *v)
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
    return send_retry(io, &cmd) ? 1 : -2;
}

int station_web_apply_json(const station_web_io_t *io, const char *body)
{
    cJSON *in = cJSON_Parse(body);
    if (!in || !cJSON_IsObject(in)) { cJSON_Delete(in); return -1; }
    int applied = 0;
    size_t nf = 0;
    const station_schema_t *sc = station_schema(&nf);
    for (size_t i = 0; i < nf && applied >= 0; i++) {
        const cJSON *v = cJSON_GetObjectItemCaseSensitive(in, sc[i].key);
        if (!v) continue;
        if (!sc[i].per_button) { int r = apply_value(io, &sc[i], 0, v); applied = r < 0 ? r : applied + r; continue; }
        if (!cJSON_IsArray(v)) continue;
        for (int b = 0; b < STATION_BUTTONS && b < cJSON_GetArraySize(v) && applied >= 0; b++) {
            int r = apply_value(io, &sc[i], b, cJSON_GetArrayItem(v, b));
            applied = r < 0 ? r : applied + r;
        }
    }
    cJSON_Delete(in);
    if (applied < 0) return applied;
    station_cmd_t save = { .kind = STATION_CMD_SAVE_CONFIG };
    return send_retry(io, &save) ? applied : -2;
}

void station_web_scan(const station_web_io_t *io, int wait_ms)
{
    station_cmd_t cmd = { .kind = STATION_CMD_WIFI_SCAN };
    if (!io->send(io->ctx, &cmd)) return;
    station_snapshot_t *s = malloc(sizeof *s);
    if (!s) return;
    for (int waited = 0; waited < wait_ms; waited += 250) {   // the core clears scan_count first
        io->sleep_ms(250);
        io->snapshot(io->ctx, s);
        if (s->scan_count) break;
    }
    free(s);
}
