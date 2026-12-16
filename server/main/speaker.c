#include "speaker.h"
#include "board.h"

#include <string.h>
#include "audio_pipeline.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "es8311_codec.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "control.h"
#include "logsink.h"
#include "nvs.h"
#include "server_core/srv_syslog.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"

extern const audio_codec_ops_t audio_codec_libopus;

#define RATE     AUDIO_SAMPLE_RATE_HZ           // a station's rate; Opus decodes any sender's to it
#define FRAME    AUDIO_SAMPLES_PER_FRAME
#define QUEUED   24                             // frames between the core and the task (~160 ms of three talkers)

static const char *TAG = "speaker";
static esp_codec_dev_handle_t dev;
static QueueHandle_t q;
static TaskHandle_t task;
static volatile bool on;
static volatile uint32_t dropped;
static int volume = SPEAKER_VOLUME;

// Codec state and decode scratch in internal RAM; the talkers' FIFOs in PSRAM.
static void *alloc_fast(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_malloc(n, MALLOC_CAP_8BIT);
}
static void *alloc_slow(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }

void speaker_voice(uint32_t session, int64_t sequence, const uint8_t *opus, size_t len, bool last)
{
    static audio_packet_t pkt;                  // one caller at a time: the core's lock
    if (!q || !on || len > sizeof pkt.data) return;
    pkt.session = session;
    pkt.sequence = (uint16_t)sequence;
    pkt.len = (uint16_t)len;
    pkt.last = last;
    memcpy(pkt.data, opus, len);
    if (xQueueSend(q, &pkt, 0) != pdTRUE) dropped++;
}

static void speaker_task(void *arg)
{
    (void)arg;
    static const audio_pipeline_cfg_t cfg = {
        .sample_rate = RATE, .frame_samples = FRAME, .bitrate = 32000, .complexity = 0,   // its encoder is never used
        .sidetone_db = -60, .volume = 100, .echo_cancel = false, .gate = false,
    };
    static audio_packet_t pkt;
    static int16_t mono[FRAME], stereo[2 * FRAME];
    audio_pipeline_t *p = NULL;
    for (;;) {
        if (!on) {
            if (p) {
                gpio_set_level(BOARD_AMP_ENABLE_GPIO, 0);
                audio_pipeline_destroy(p);
                p = NULL;
                ESP_LOGI(TAG, "event=\"off\" dropped=%u stack_free=%u", (unsigned)dropped, (unsigned)uxTaskGetStackHighWaterMark(NULL));
            }
            xQueueReset(q);
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        if (!p) {                               // newly on: nothing of the last time carries over
            xQueueReset(q);
            dropped = 0;
            p = audio_pipeline_create(&audio_codec_libopus, &cfg, alloc_fast, alloc_slow);
            if (!p) { ESP_LOGE(TAG, "event=\"failed\" reason=\"no memory for the decoders\""); on = false; continue; }
            gpio_set_level(BOARD_AMP_ENABLE_GPIO, 1);
        }
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        while (xQueueReceive(q, &pkt, 0) == pdTRUE) audio_pipeline_receive(p, &pkt, now);
        audio_pipeline_render(p, NULL, mono, now);
        for (int k = 0; k < FRAME; k++) stereo[2 * k] = stereo[2 * k + 1] = mono[k];
        esp_codec_dev_write(dev, stereo, sizeof stereo);    // blocks until the DMA has room: the 20 ms pace
    }
}

esp_err_t speaker_start(void)
{
    gpio_config_t amp = { .pin_bit_mask = 1ULL << BOARD_AMP_ENABLE_GPIO, .mode = GPIO_MODE_OUTPUT };
    gpio_config(&amp);
    gpio_set_level(BOARD_AMP_ENABLE_GPIO, 0);

    i2c_master_bus_handle_t bus;
    i2c_master_bus_config_t bc = {
        .i2c_port = I2C_NUM_0, .sda_io_num = BOARD_CODEC_SDA_GPIO, .scl_io_num = BOARD_CODEC_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bc, &bus);
    if (err != ESP_OK) { ESP_LOGE(TAG, "event=\"failed\" reason=\"I2C: %s\"", esp_err_to_name(err)); return err; }

    i2s_chan_handle_t tx;
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cc.auto_clear = true;                       // silence, not the last frame repeated, when nothing is written
    err = i2s_new_channel(&cc, &tx, NULL);
    if (err != ESP_OK) { ESP_LOGE(TAG, "event=\"failed\" reason=\"I2S: %s\"", esp_err_to_name(err)); return err; }
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = { .mclk = BOARD_CODEC_MCLK_GPIO, .bclk = BOARD_CODEC_BCLK_GPIO, .ws = BOARD_CODEC_LRCK_GPIO,
                      .dout = BOARD_CODEC_DIN_GPIO, .din = I2S_GPIO_UNUSED },
    };
    sc.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;   // 6.144 MHz: a clock the ES8311 has a divider for at 24 kHz
    err = i2s_channel_init_std_mode(tx, &sc);
    if (err != ESP_OK) { ESP_LOGE(TAG, "event=\"failed\" reason=\"I2S: %s\"", esp_err_to_name(err)); return err; }
    i2s_channel_enable(tx);                     // the codec's open disables it before configuring: on, so that is no error

    audio_codec_i2c_cfg_t ic = { .port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = bus };   // 0x18, shifted
    audio_codec_i2s_cfg_t ds = { .port = I2S_NUM_0, .tx_handle = tx };
    const audio_codec_ctrl_if_t *ctrl = audio_codec_new_i2c_ctrl(&ic);
    const audio_codec_data_if_t *data = audio_codec_new_i2s_data(&ds);
    es8311_codec_cfg_t ec = {
        .ctrl_if = ctrl, .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC, .pa_pin = -1,   // the amplifier is ours
        .use_mclk = true, .mclk_div = 256,
        .hw_gain = { .pa_voltage = 5.0, .codec_dac_voltage = 3.3 },               // the NS4150B on 5 V
    };
    const audio_codec_if_t *codec = ctrl && data ? es8311_codec_new(&ec) : NULL;
    esp_codec_dev_cfg_t dc = { .dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = codec, .data_if = data };
    dev = codec ? esp_codec_dev_new(&dc) : NULL;
    esp_codec_dev_sample_info_t fs = { .bits_per_sample = 16, .channel = 2, .channel_mask = 0x03, .sample_rate = RATE };
    if (!dev || esp_codec_dev_open(dev, &fs) != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "event=\"failed\" reason=\"the codec does not answer\"");
        dev = NULL;
        return ESP_FAIL;
    }
    esp_codec_dev_set_out_vol(dev, volume);

    q = xQueueCreateWithCaps(QUEUED, sizeof(audio_packet_t), MALLOC_CAP_SPIRAM);
    if (!q || xTaskCreatePinnedToCore(speaker_task, "speaker", SPEAKER_TASK_STACK, NULL, SPEAKER_TASK_PRIO, &task,
                                      SPEAKER_TASK_CORE) != pdPASS) {
        ESP_LOGE(TAG, "event=\"failed\" reason=\"no memory\"");
        task = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "event=\"ready\" rate=%d volume=%d", RATE, SPEAKER_VOLUME);
    return ESP_OK;
}

bool speaker_ready(void) { return task != NULL; }

void speaker_paths(srv_t *s, char *buf, size_t cap)
{
    buf[0] = 0;
    uint32_t m = srv_monitor(s);
    for (int i = 0; i < SRV_CHANNELS_MAX; i++) {
        char path[2 * SRV_NAME_MAX];
        if (!(m >> i & 1) || !srv_channel_path(s, (uint32_t)i, path, sizeof path)) continue;
        if (buf[0]) strlcat(buf, "\n", cap);
        strlcat(buf, path, cap);
    }
}

void speaker_save(const char *paths, bool broadcast)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open("pa", NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_str(h, "channels", paths);
        if (err == ESP_OK) err = nvs_set_u8(h, "volume", (uint8_t)volume);
        if (err == ESP_OK) err = nvs_set_u8(h, "all", broadcast);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "event=\"save_failed\" reason=\"%s\"", esp_err_to_name(err));
}

void speaker_restore(srv_t *s)
{
    if (!task || !s) return;
    static char paths[SPEAKER_PATHS_MAX];
    size_t len = sizeof paths;
    uint8_t v = SPEAKER_VOLUME, all = 0;
    nvs_handle_t h;
    if (nvs_open("pa", NVS_READONLY, &h) != ESP_OK) return;     // nothing saved yet
    if (nvs_get_str(h, "channels", paths, &len) != ESP_OK) paths[0] = 0;
    nvs_get_u8(h, "volume", &v);
    nvs_get_u8(h, "all", &all);                                    // absent before broadcast existed: off
    nvs_close(h);
    speaker_set_volume(v);

    uint32_t m = 0;
    core_lock();
    for (char *p = paths, *e; *p; p = e + (*e != 0)) {
        e = p + strcspn(p, "\n");
        for (int i = 0; i < SRV_CHANNELS_MAX; i++) {
            char path[2 * SRV_NAME_MAX];
            if (srv_channel_path(s, (uint32_t)i, path, sizeof path) && strlen(path) == (size_t)(e - p) && !memcmp(path, p, (size_t)(e - p)))
                m |= 1u << i;
        }
    }
    srv_set_monitor(s, m);
    srv_set_broadcast(s, all != 0);
    core_unlock();
    for (char *p = paths; (p = strchr(p, '\n')); ) *p++ = ',';
    static char msg[SPEAKER_PATHS_MAX + 128];
    snprintf(msg, sizeof msg, "event=\"restored\" channels=\"%s\" volume=%d broadcast=%s%s", paths, volume, all ? "on" : "off",
             m || !paths[0] ? "" : " note=\"none of the saved channels exists now\"");
    logsink_line(SRV_LOG_NOTICE, "pa", msg);
    speaker_play(m != 0);
}

void speaker_play(bool play)
{
    if (!task) return;
    on = play;
    xTaskNotifyGive(task);
}

int speaker_volume(void) { return volume; }

void speaker_set_volume(int v)
{
    volume = v < 0 ? 0 : v > 100 ? 100 : v;
    if (dev) esp_codec_dev_set_out_vol(dev, volume);     // the codec's registers over I2C; the stream is untouched
}
