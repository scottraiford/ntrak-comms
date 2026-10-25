#pragma once
// Shared between the UI's source files only.
#include <stdbool.h>
#include <stdint.h>
#include "lvgl/lvgl.h"
#include "contracts/station_msg.h"

void ui_send(const station_cmd_t *cmd);
const station_snapshot_t *ui_snapshot(void);
void ui_open_config(void);
void ui_close_config(void);
bool ui_config_key(uint32_t key);
const char *ui_state_text(station_state_t s);

// splash
void      ui_splash_build(const uint8_t *logo_rgb565);
lv_obj_t *ui_splash_screen(void);
void      ui_splash_set_status(const char *text);
void      ui_splash_start_wipe(uint32_t now_ms);
void      ui_splash_tick(uint32_t now_ms);
void      ui_splash_show_colored(void);

// ptt
void      ui_ptt_build(void);
lv_obj_t *ui_ptt_screen(void);
void      ui_ptt_update(void);                 // from the snapshot, no animation
void      ui_ptt_joining(int idx);
void      ui_ptt_joined(int idx);
void      ui_ptt_denied(int idx);
void      ui_ptt_transmitting(bool on);

// config
void      ui_config_build(void);
lv_obj_t *ui_config_screen(void);
void      ui_config_open(void);
void      ui_config_update(const station_evt_t *ev);
void      ui_config_debug_goto(int pane, int index);
