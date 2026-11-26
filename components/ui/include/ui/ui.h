#pragma once

// Device entry point. Creates the LVGL display on the CoreS3 panel, the touch
// input device, and the UI task. Events for the UI arrive on contracts_t.evt_q
// and the snapshot is read under contracts_t.snapshot_mutex.

#include "esp_err.h"
#include "contracts/contracts.h"

#define UI_TASK_CORE      0
#define UI_TASK_PRIORITY  4
#define UI_TASK_STACK     (10 * 1024)
// Two draw buffers of 5 lines (6.4 KB of DMA-capable internal RAM): LVGL renders one stripe
// while the other is on the SPI bus. Single-buffered, render waited for each transfer and a
// full-screen repaint took ~35 ms; the bus itself needs 30.7 ms at 40 MHz, so that is the
// floor whatever the buffers. Internal RAM is the scarce thing (docs/protocol.md, "Resource budget").
#define UI_DRAW_LINES     5
#define UI_DRAW_BUFFERS   2

esp_err_t ui_start(const contracts_t *c);
