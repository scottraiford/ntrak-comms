#pragma once

// Device entry point. Creates the LVGL display on the CoreS3 panel, the touch
// input device, and the UI task. Events for the UI arrive on contracts_t.evt_q
// and the snapshot is read under contracts_t.snapshot_mutex.

#include "esp_err.h"
#include "contracts/contracts.h"

#define UI_TASK_CORE      0
#define UI_TASK_PRIORITY  4
#define UI_TASK_STACK     (10 * 1024)
#define UI_DRAW_LINES     10      // per draw buffer; draw speed is not a concern

esp_err_t ui_start(const contracts_t *c);
