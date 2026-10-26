#include "ui/ui.h"
#include "ui/ui_core.h"
#include "bsp/bsp.h"

#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl/lvgl.h"
#include "splash_logo.h"

#include <string.h>

static const char *TAG = "ui";

extern const uint8_t splash_logo_bin_start[] asm("_binary_splash_logo_bin_start");

static const contracts_t *contracts;
static bsp_display_t display;
static lv_display_t *disp;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void send_cmd(void *ctx, const station_cmd_t *cmd)
{
    (void)ctx;
    if (xQueueSend(contracts->cmd_q, cmd, 0) != pdTRUE) ESP_LOGW(TAG, "command queue full");
}

static bool on_color_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *ev, void *user)
{
    (void)io; (void)ev;
    lv_display_flush_ready(user);
    return false;
}

static void flush_cb(lv_display_t *d, const lv_area_t *area, uint8_t *px)
{
    // LVGL renders RGB565 little-endian; the panel takes each pixel high byte first over SPI.
    // Unswapped, the theme's dark green showed light blue and the list's darker green pink
    // (bench, 2026-10-26).
    lv_draw_rgb565_swap(px, (uint32_t)lv_area_get_size(area));
    esp_lcd_panel_draw_bitmap(display.panel, area->x1, area->y1, area->x2 + 1, area->y2 + 1, px);
    (void)d;   // flush_ready comes from on_color_done
}

static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    touch_point_t pts[TOUCH_MAX_POINTS];
    int n = 0;
    if (bsp_touch_read(pts, TOUCH_MAX_POINTS, &n) != ESP_OK) n = 0;
    bool pressed; int16_t x, y;
    ui_touch_points(pts, n, now_ms(), &pressed, &x, &y);
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    data->point.x = x;
    data->point.y = y;
}

static void ui_task(void *arg)
{
    (void)arg;
    ui_sink_t sink = { .send = send_cmd };
    ui_init(&sink, splash_logo_bin_start, now_ms());
    station_evt_t ev;
    station_snapshot_t *snap = heap_caps_malloc(sizeof *snap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!snap) { ESP_LOGE(TAG, "no memory for the snapshot copy"); vTaskDelete(NULL); }
    for (;;) {
        if (xQueueReceive(contracts->evt_q, &ev, pdMS_TO_TICKS(10)) == pdTRUE) {
            xSemaphoreTake(contracts->snapshot_mutex, portMAX_DELAY);
            memcpy(snap, contracts->snapshot, sizeof *snap);
            xSemaphoreGive(contracts->snapshot_mutex);
            ui_apply(&ev, snap);
        }
        ui_tick(now_ms());
        lv_timer_handler();
    }
}

esp_err_t ui_start(const contracts_t *c)
{
    contracts = c;
    esp_err_t err = bsp_display_init(&display);
    if (err != ESP_OK) { ESP_LOGW(TAG, "no display: %s", esp_err_to_name(err)); return err; }

    lv_init();
    lv_tick_set_cb(now_ms);
    disp = lv_display_create(320, 240);
    size_t buf_bytes = 320 * UI_DRAW_LINES * sizeof(uint16_t);
    void *b1 = heap_caps_malloc(buf_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void *b2 = UI_DRAW_BUFFERS > 1 ? heap_caps_malloc(buf_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) : NULL;
    if (!b1 || (UI_DRAW_BUFFERS > 1 && !b2)) return ESP_ERR_NO_MEM;
    lv_display_set_buffers(disp, b1, b2, buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, flush_cb);
    esp_lcd_panel_io_callbacks_t cbs = { .on_color_trans_done = on_color_done };
    esp_lcd_panel_io_register_event_callbacks(display.io, &cbs, disp);

    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, touch_read);

    BaseType_t ok = xTaskCreatePinnedToCore(ui_task, "ui", UI_TASK_STACK, NULL, UI_TASK_PRIORITY, NULL, UI_TASK_CORE);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
