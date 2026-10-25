// ntrak-comms — M5Stack CoreS3 / CoreS3 SE intercom station.
//
// Ordering only. If this file grows a decision, it belongs in `station`.
// See docs/architecture.md.
//
// bsp_init is a transcription of M5's bring-up sequences that has never run;
// everything above it is host-tested. On hardware, the first boot's job is
// the checklist in docs/hardware.md, starting with the heap line below.

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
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
    if (station_update_mode()) ESP_LOGW(TAG, "remote configuration: audio not started");
    else TRY(audio_start(&c));
    TRY(ui_start(&c));
    TRY(station_start());

    ESP_LOGI(TAG, "internal heap free %u (largest %u), psram free %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
