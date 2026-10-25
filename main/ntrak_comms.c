// ntrak-comms — M5Stack CoreS3 / CoreS3 SE intercom station.
//
// Ordering only. If this file grows a decision, it belongs in `station`.
// See docs/architecture.md.
//
// Every subsystem below is an unimplemented stub returning
// ESP_ERR_NOT_SUPPORTED: no hardware has been on the bench, and CoreS3
// bring-up is not something to write blind. Nothing starts a task, so the
// firmware idles. The wiring is here so the component dependency graph is
// exercised by the compiler rather than trusted.

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#include "bsp/bsp.h"
#include "station/station.h"
#include "audio/audio.h"
#include "mumble/mumble.h"
#include "ui/ui.h"

static const char *TAG = "ntrak";

#define TRY(call) ESP_LOGI(TAG, "%-24s -> %s", #call, esp_err_to_name(call))

void app_main(void)
{
    static contracts_t c;      // the other components keep a pointer to it

    TRY(bsp_init());
    TRY(station_init(&c));
    TRY(audio_start(&c));
    TRY(ui_start(&c));
    TRY(station_start());

    ESP_LOGI(TAG, "scaffold: nothing started, idling");

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
