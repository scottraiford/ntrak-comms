#pragma once
// Reading and writing station_config_t fields by station_field_t id - the one
// place that knows each field's width and type. Used by the core (SET_FIELD),
// the configuration UI, the simulator and the Mac program.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "contracts/station_msg.h"

// Strings come from `str`, numbers from `arg`; `index` selects the button for
// the BUTTON_* fields. Returns false for an unknown field.
bool station_config_set_field(station_config_t *c, int field, int index, const char *str, int32_t arg);
// Renders the field as text (numbers in decimal). Returns false for an unknown field.
bool station_config_get_field(const station_config_t *c, int field, int index, char *out, size_t cap);

// Access tokens, kept as one comma-joined list (station_config_t.access_tokens). A code is
// 1..STATION_TOKEN_LEN bytes with no comma and no space at either end; the list holds at most
// STATION_TOKENS_MAX codes, each once.
//
// normalize: trims spaces around each entry and drops empty, over-long and repeated ones and any
// past the limit. dst may be src. Setting the field normalizes what it is given.
void station_tokens_normalize(char *dst, size_t cap, const char *src);
int  station_tokens_count(const char *list);
bool station_tokens_get(const char *list, int i, char *out, size_t cap);          // false past the end
// Adds one code, trimmed. false: empty, too long, a comma, already there, or the list is full.
bool station_tokens_add(char *list, size_t cap, const char *token);
bool station_tokens_remove(char *list, size_t cap, int i);                       // false past the end
