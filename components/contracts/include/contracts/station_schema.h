#pragma once

// One description of every configurable field, in the order the configuration
// tree presents them (docs/ui.md §5). The touch UI's panes and the remote
// configuration page both render from this table, so a field added here shows
// up in both; test_station checks that every station_field_t has an entry and
// round-trips through station_config_set_field / get_field.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "station_msg.h"

typedef enum {
    STATION_KIND_TEXT,       // free text up to max_len
    STATION_KIND_PASSWORD,   // text; never hidden on the device (docs/ui.md §5)
    STATION_KIND_NUMBER,     // integer min..max
    STATION_KIND_SSID,       // text, offered the WiFi scan results
    STATION_KIND_CHANNEL,    // text, offered the server's channel paths
    STATION_KIND_PALETTE,    // index into station_palette
    STATION_KIND_DB,         // integer min..max in dB, offered station_db_presets
    STATION_KIND_CHOICE,     // an index 0..n_choices-1 into `choices`
    STATION_KIND_SLIDER,     // integer min..max in `unit`, set with a slider
    STATION_KIND_TOKENS,     // a list of codes, comma-joined (station_tokens_*); added and deleted one at a time
} station_kind_t;

// Kinds whose value is an integer (the rest are strings).
bool station_kind_numeric(station_kind_t k);

typedef struct {
    station_field_t field;
    const char     *key;        // the name on the wire (JSON) and in stations.csv
    const char     *label;
    const char     *group;      // station_groups id
    station_kind_t  kind;
    bool            per_button; // indexed 0..STATION_BUTTONS-1
    int32_t         min, max;   // NUMBER, DB, PALETTE
    uint16_t        max_len;    // strings, excluding the terminator
    const char     *help;       // one line, or NULL
    const char *const *choices; // CHOICE: the options' names, in index order
    uint8_t         n_choices;
    const char     *unit;       // SLIDER: shown after the value ("ms", "dBFS"); may be NULL
} station_schema_t;

typedef struct { const char *id; const char *title; } station_group_t;

const station_schema_t *station_schema(size_t *count);
const station_schema_t *station_schema_find(station_field_t field);
const station_group_t  *station_groups(size_t *count);

#define STATION_PALETTE_N 8
extern const uint32_t station_palette[STATION_PALETTE_N];      // 0xRRGGBB, docs/ui.md §7

// Sidetone levels the UIs offer; any value in the field's range is accepted.
typedef struct { const char *name; int8_t db; } station_db_preset_t;
#define STATION_DB_PRESETS 4
extern const station_db_preset_t station_db_presets[STATION_DB_PRESETS];
