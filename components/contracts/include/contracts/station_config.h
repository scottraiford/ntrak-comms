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
