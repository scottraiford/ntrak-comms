#pragma once

#include "esp_err.h"
#include "contracts/contracts.h"

#define UI_TASK_CORE      0
#define UI_TASK_PRIORITY  4

esp_err_t ui_start(const contracts_t *c);

// Called by `station` when the published snapshot changes. Copies and returns;
// never blocks on anything but its own rendering.
void ui_publish(const station_snapshot_t *snap);
