#include "audio_gate.h"
#include <math.h>

#define FULL 32768

void audio_gate_config(audio_gate_t *g, int sample_rate, bool on, int level_dbfs,
                       int attack_ms, int hold_ms, int release_ms)
{
    g->on = on;
    g->block = sample_rate / 1000;
    double rms = 32768.0 * pow(10.0, level_dbfs / 20.0);
    g->open_sq = (int64_t)(rms * rms * g->block);
    g->close_sq = (int64_t)(rms * rms * g->block * pow(10.0, -AUDIO_GATE_HYST_DB / 10.0));
    int a = attack_ms * g->block, r = release_ms * g->block;
    g->attack_step = a > 0 ? (FULL + a - 1) / a : FULL;
    g->release_step = r > 0 ? (FULL + r - 1) / r : FULL;
    g->hold_samples = hold_ms * g->block;
    if (!on) { g->gain = FULL; g->open = true; g->hold_left = 0; }
}

void audio_gate_reset(audio_gate_t *g)
{
    g->gain = g->on ? 0 : FULL;
    g->open = !g->on;
    g->hold_left = 0;
}

void audio_gate_apply(audio_gate_t *g, const int16_t *detect, int16_t *buf, int n)
{
    if (!g->on) return;
    for (int b = 0; b + g->block <= n; b += g->block) {
        int64_t sq = 0;
        for (int i = b; i < b + g->block; i++) sq += (int32_t)detect[i] * detect[i];
        if (sq >= g->open_sq) { g->open = true; g->hold_left = g->hold_samples; }
        else if (g->hold_left > 0) g->hold_left -= g->block;
        else if (sq < g->close_sq) g->open = false;
        for (int i = b; i < b + g->block; i++) {
            if (g->open) { g->gain += g->attack_step; if (g->gain > FULL) g->gain = FULL; }
            else { g->gain -= g->release_step; if (g->gain < 0) g->gain = 0; }
            buf[i] = (int16_t)(((int32_t)buf[i] * g->gain) >> 15);
        }
    }
}

bool audio_gate_is_open(const audio_gate_t *g) { return g->open; }
