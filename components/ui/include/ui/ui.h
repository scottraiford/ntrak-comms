#pragma once

// Device entry point. Creates the LVGL display on the CoreS3 panel, the touch
// input device, and the UI task. Events for the UI arrive on contracts_t.evt_q
// and the snapshot is read under contracts_t.snapshot_mutex.

#include "esp_err.h"
#include "contracts/contracts.h"

#define UI_TASK_CORE      0
#define UI_TASK_PRIORITY  4
#define UI_TASK_STACK     (10 * 1024)
// One draw buffer of 5 lines (3.2 KB of DMA-capable internal RAM). Single-buffered,
// so render waits for each SPI transfer; a full-screen repaint is ~35 ms. Draw speed
// is not a concern; internal RAM is (docs/protocol.md, "Resource budget").
#define UI_DRAW_LINES     5
#define UI_DRAW_BUFFERS   1

esp_err_t ui_start(const contracts_t *c);
