#include "status_led.h"
#include "board.h"
#include "control.h"
#include "net.h"
#include "web.h"

#include <math.h>
#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define STEP_MS        20
#define BREATH_MS    4000
#define LEVEL_FLOOR  0.08f      // breathing never quite goes dark: dark means not running
#define LEVEL_TOP    0.35f      // gentle, not a beacon
#define LEVEL_SIGNAL 0.80f      // what a person asked for: easy to count
#define GAMMA        2.2f

// A requested sequence: on/off steps, played once over the normal patterns.
#define SEQ_MAX 64
typedef struct { bool on; uint16_t ms; } step_t;
static step_t seq[SEQ_MAX];
static int seq_n, seq_i;
static uint32_t seq_step_end;
static portMUX_TYPE seq_mux = portMUX_INITIALIZER_UNLOCKED;
static bool normal_enabled;

static float perceived(float b) { return powf(b, GAMMA); }

static void seq_set(const step_t *s, int n)
{
    portENTER_CRITICAL(&seq_mux);
    memcpy(seq, s, (size_t)n * sizeof *s);
    seq_n = n;
    seq_i = 0;
    seq_step_end = 0;
    portEXIT_CRITICAL(&seq_mux);
}

void status_led_digits(const char *digits)
{
    step_t s[SEQ_MAX];
    int n = 0;
    s[n++] = (step_t){ false, 800 };                       // a clear start
    for (const char *d = digits; *d && n < SEQ_MAX - 24; d++) {
        if (*d < '0' || *d > '9') continue;
        if (d != digits) s[n++] = (step_t){ false, 1000 }; // between digits
        if (*d == '0') { s[n++] = (step_t){ true, 1000 }; s[n++] = (step_t){ false, 300 }; continue; }
        for (int k = 0; k < *d - '0'; k++) { s[n++] = (step_t){ true, 220 }; s[n++] = (step_t){ false, 300 }; }
    }
    s[n++] = (step_t){ false, 1200 };                      // a clear end before the normal pattern returns
    seq_set(s, n);
}

void status_led_flash(int count)
{
    step_t s[SEQ_MAX];
    int n = 0;
    for (int k = 0; k < count && n < SEQ_MAX - 2; k++) { s[n++] = (step_t){ true, 70 }; s[n++] = (step_t){ false, 90 }; }
    s[n++] = (step_t){ false, 600 };
    seq_set(s, n);
}

// The step to show now, or -1 when no sequence is playing.
static int seq_level(uint32_t ms)
{
    int on = -1;
    portENTER_CRITICAL(&seq_mux);
    if (seq_i < seq_n) {
        if (!seq_step_end) seq_step_end = ms + seq[seq_i].ms;
        else if ((int32_t)(ms - seq_step_end) >= 0 && ++seq_i < seq_n) seq_step_end = ms + seq[seq_i].ms;
        if (seq_i < seq_n) on = seq[seq_i].on;
    }
    portEXIT_CRITICAL(&seq_mux);
    return on;
}

static float normal_level(uint32_t ms, int tick)
{
    if (!normal_enabled) return 0.0f;
    if (net_ap_active()) return (ms / 500) % 2 ? perceived(LEVEL_TOP) : 0.0f;   // the setup network is open
    if (!net_up()) return (ms / 125) % 2 ? perceived(LEVEL_TOP) : 0.0f;
    if (web_ota_seconds_left()) {                          // two quick pulses every 2 s
        uint32_t p = ms % 2000;
        return (p < 120 || (p >= 280 && p < 400)) ? perceived(LEVEL_TOP) : 0.0f;
    }
    static int talking;
    srv_t *s = control_core();
    if (s && tick % 5 == 0) { core_lock(); talking = srv_talking(s); core_unlock(); }
    if (talking) return perceived(LEVEL_TOP);
    float ph = (float)(ms % BREATH_MS) / BREATH_MS;
    float b = 0.5f - 0.5f * cosf(2.0f * 3.14159265f * ph);
    return perceived(LEVEL_FLOOR + (LEVEL_TOP - LEVEL_FLOOR) * b);
}

static void led_task(void *arg)
{
    (void)arg;
    for (int tick = 0;; tick++) {
        uint32_t ms = (uint32_t)(esp_timer_get_time() / 1000);
        int on = seq_level(ms);
        board_led(on >= 0 ? (on ? perceived(LEVEL_SIGNAL) : 0.0f) : normal_level(ms, tick));
        vTaskDelay(pdMS_TO_TICKS(STEP_MS));
    }
}

esp_err_t status_led_start(bool enabled)
{
    normal_enabled = enabled;
    board_led(0);
    return xTaskCreate(led_task, "led", 2048, NULL, 2, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
