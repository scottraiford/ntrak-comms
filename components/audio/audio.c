#include "audio/audio.h"
#include "audio_pipeline.h"
#include "bsp/bsp.h"

#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/task.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "audio";

extern const audio_codec_ops_t audio_codec_libopus;

static const contracts_t *contracts;
static bsp_audio_t        io;
static audio_pipeline_t  *pipe_;
static volatile bool      want_muted = true;      // mic closed until the station opens it
static volatile uint8_t   want_volume = STATION_VOLUME_BOOT;
static volatile int       want_sidetone = -15;
static volatile uint32_t  want_bitrate = 32000;
static volatile bool      want_aec = true;
static volatile bool      want_gate;              // the mic gate, off until the station says otherwise
static volatile int       want_gate_level = STATION_GATE_LEVEL_DEFAULT, want_gate_attack = STATION_GATE_ATTACK_DEFAULT,
                          want_gate_hold = STATION_GATE_HOLD_DEFAULT, want_gate_release = STATION_GATE_RELEASE_DEFAULT;
static volatile uint32_t  want_gate_gen;          // bumped after the five are written: the task re-reads them

void audio_set_mic_muted(bool muted)  { want_muted = muted; }
void audio_set_volume(uint8_t v)      { want_volume = v; }
void audio_set_sidetone_db(int db)    { want_sidetone = db; }
void audio_set_bitrate(uint32_t b)    { want_bitrate = b; }
void audio_set_echo_cancel(bool on)   { want_aec = on; }
void audio_set_gate(bool on, int level_dbfs, int attack_ms, int hold_ms, int release_ms)
{
    want_gate = on; want_gate_level = level_dbfs; want_gate_attack = attack_ms; want_gate_hold = hold_ms; want_gate_release = release_ms;
    want_gate_gen++;
}

static void *alloc_internal(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
static void *alloc_psram(size_t n)    { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
static uint32_t now_ms(void)          { return (uint32_t)(esp_timer_get_time() / 1000); }

// Bring-up aid: every 5 s, what came in on each I2S slot, what went out, and how
// long the frame's work took. Both capture slots, because which one the ES8388
// puts the headset mic on is a bench question.
typedef struct { uint32_t frames, bad_reads, ducked, gate_open; int64_t sq_l, sq_r, sq_out; int peak_l, peak_r, peak_out; int64_t enc_max, cond_max, work_max; } diag_t;
static diag_t dg;
static int dbfs(int64_t sq, uint32_t n) { if (!n || !sq) return -99; return (int)(10.0 * log10((double)sq / n / (32768.0 * 32768.0))); }
static void diag_log(bool muted)
{
    uint32_t n = dg.frames * AUDIO_FRAME;
    ESP_LOGI(TAG, "diag: %lu frames, %lu bad reads, %lu ducked, %lu gate open | in L %d dBFS (peak %d) R %d dBFS (peak %d) | out %d dBFS (peak %d) | mic %s | echo delay %d ms, removed %.0f dB | condition max %lld us, encode max %lld us, frame work max %lld us",
             (unsigned long)dg.frames, (unsigned long)dg.bad_reads, (unsigned long)dg.ducked, (unsigned long)dg.gate_open, dbfs(dg.sq_l, n), dg.peak_l, dbfs(dg.sq_r, n), dg.peak_r,
             dbfs(dg.sq_out, n), dg.peak_out, muted ? "closed" : "OPEN", audio_pipeline_echo_delay_ms(pipe_), (double)audio_pipeline_echo_erle_db(pipe_),
             dg.cond_max, dg.enc_max, dg.work_max);
    memset(&dg, 0, sizeof dg);
}

// The ES8388 is a stereo codec on stereo I2S slots: capture takes the slot the
// headset mic arrives on (AUDIO_MIC_SLOT), playback writes the same frame to both.
static void audio_task(void *arg)
{
    (void)arg;
    const size_t stereo_bytes = AUDIO_FRAME * 2 * sizeof(int16_t);
    int16_t *in  = alloc_internal(stereo_bytes);      // DMA-adjacent, hot: internal
    int16_t *out = alloc_internal(stereo_bytes);
    int16_t *mic = alloc_internal(AUDIO_FRAME * sizeof(int16_t));
    int16_t *mix = alloc_internal(AUDIO_FRAME * sizeof(int16_t));
    if (!in || !out || !mic || !mix) { ESP_LOGE(TAG, "no internal RAM for frame buffers"); vTaskDelete(NULL); }

    bool muted = true;
    uint8_t volume = want_volume;
    int sidetone = want_sidetone;
    uint32_t bitrate = want_bitrate;
    bool aec = want_aec;
    uint32_t gate_gen = want_gate_gen;
    audio_pipeline_set_mic_muted(pipe_, true);

    memset(out, 0, stereo_bytes);
    size_t n;
    i2s_channel_write(io.tx, out, stereo_bytes, &n, portMAX_DELAY);   // prime playback DMA

    for (;;) {
        // Paced by the ADC: one read per 20 ms frame.
        if (i2s_channel_read(io.rx, in, stereo_bytes, &n, portMAX_DELAY) != ESP_OK || n != stereo_bytes) { dg.bad_reads++; continue; }
        int64_t t_work = esp_timer_get_time();
        for (int i = 0; i < AUDIO_FRAME; i++) {
            mic[i] = in[2 * i + AUDIO_MIC_SLOT];
            int l = in[2 * i], r = in[2 * i + 1];
            dg.sq_l += (int64_t)l * l; dg.sq_r += (int64_t)r * r;
            if (abs(l) > dg.peak_l) dg.peak_l = abs(l);
            if (abs(r) > dg.peak_r) dg.peak_r = abs(r);
        }

        if (muted != want_muted) { muted = want_muted; audio_pipeline_set_mic_muted(pipe_, muted); }
        if (volume != want_volume) { volume = want_volume; audio_pipeline_set_volume(pipe_, volume); }
        if (sidetone != want_sidetone) { sidetone = want_sidetone; audio_pipeline_set_sidetone_db(pipe_, sidetone); }
        if (bitrate != want_bitrate) { bitrate = want_bitrate; audio_pipeline_set_bitrate(pipe_, (int)bitrate); }
        if (aec != want_aec) { aec = want_aec; audio_pipeline_set_echo_cancel(pipe_, aec); }
        if (gate_gen != want_gate_gen) {
            gate_gen = want_gate_gen;
            audio_pipeline_set_gate(pipe_, want_gate, want_gate_level, want_gate_attack, want_gate_hold, want_gate_release);
        }

        int64_t t_cond = esp_timer_get_time();
        audio_pipeline_condition(pipe_, mic);
        if (esp_timer_get_time() - t_cond > dg.cond_max) dg.cond_max = esp_timer_get_time() - t_cond;
        audio_packet_t pkt;
        int64_t t_enc = esp_timer_get_time();
        bool got = audio_pipeline_capture(pipe_, mic, &pkt);
        if (got && audio_pipeline_ducking(pipe_)) dg.ducked++;
        if (got && audio_pipeline_gate_open(pipe_)) dg.gate_open++;
        if (esp_timer_get_time() - t_enc > dg.enc_max) dg.enc_max = esp_timer_get_time() - t_enc;
        if (got) {
            if (xRingbufferSend(contracts->tx_ring, &pkt, sizeof pkt, 0) != pdTRUE) ESP_LOGD(TAG, "tx ring full");
            else if (contracts->tx_wake) contracts->tx_wake();
        }

        uint32_t t = now_ms();
        size_t sz;
        audio_packet_t *rx;
        while ((rx = xRingbufferReceive(contracts->rx_ring, &sz, 0)) != NULL) {
            audio_pipeline_receive(pipe_, rx, t);
            vRingbufferReturnItem(contracts->rx_ring, rx);
        }

        audio_pipeline_render(pipe_, mic, mix, t);
        for (int i = 0; i < AUDIO_FRAME; i++) {
            out[2 * i] = out[2 * i + 1] = mix[i];
            dg.sq_out += (int64_t)mix[i] * mix[i];
            if (abs(mix[i]) > dg.peak_out) dg.peak_out = abs(mix[i]);
        }
        if (esp_timer_get_time() - t_work > dg.work_max) dg.work_max = esp_timer_get_time() - t_work;
        if (++dg.frames >= 250) diag_log(muted);
        i2s_channel_write(io.tx, out, stereo_bytes, &n, portMAX_DELAY);
    }
}

esp_err_t audio_start(const contracts_t *c)
{
    contracts = c;
    esp_err_t err = bsp_audio_init(&io, AUDIO_SAMPLE_RATE);
    if (err != ESP_OK) { ESP_LOGW(TAG, "no audio path: %s", esp_err_to_name(err)); return err; }

    audio_pipeline_cfg_t cfg = {
        .sample_rate = AUDIO_SAMPLE_RATE, .frame_samples = AUDIO_FRAME,
        .bitrate = (int)want_bitrate, .complexity = AUDIO_COMPLEXITY,
        .sidetone_db = want_sidetone, .volume = want_volume, .echo_cancel = want_aec,
        .gate = want_gate, .gate_level_dbfs = want_gate_level, .gate_attack_ms = want_gate_attack,
        .gate_hold_ms = want_gate_hold, .gate_release_ms = want_gate_release,
    };
    // Codec state and decode scratch internal; the three jitter FIFOs in PSRAM.
    pipe_ = audio_pipeline_create(&audio_codec_libopus, &cfg, alloc_internal, alloc_psram);
    if (!pipe_) return ESP_ERR_NO_MEM;
    ESP_LOGI(TAG, "pipeline up: %d Hz, %d-sample frames, %d kbps, internal heap free %u",
             AUDIO_SAMPLE_RATE, AUDIO_FRAME, (int)want_bitrate / 1000,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));

    BaseType_t ok = xTaskCreatePinnedToCore(audio_task, "audio", AUDIO_TASK_STACK, NULL,
                                            AUDIO_TASK_PRIORITY, NULL, AUDIO_TASK_CORE);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
