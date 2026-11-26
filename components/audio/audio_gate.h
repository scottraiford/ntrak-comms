#pragma once

// A noise gate on the transmitted mic, platform-free. It watches the conditioned mic (after the
// high-pass and the echo canceller, so the far end's echo does not hold it open) in 1 ms blocks
// and scales what is encoded:
//
//   - opens when a block's RMS reaches the trigger level, the gain rising to full over `attack`;
//   - stays open for `hold` after the last block at or over the level;
//   - then closes once a block is 3 dB under the level, the gain falling to silence over `release`.
//
// Gain changes are linear ramps, sample by sample, so opening and closing never click. Nothing is
// delayed: there is no look-ahead, so a slow attack softens the very start of a word. Off, the
// gain is exactly 1 and the mic passes untouched.

#include <stdbool.h>
#include <stdint.h>

#define AUDIO_GATE_HYST_DB 3      // closes this far under the trigger level: no chatter at the edge

typedef struct {
    bool     on;
    int      block;               // samples per 1 ms
    int64_t  open_sq, close_sq;   // block sums of squares at the trigger level and 3 dB under it
    int32_t  attack_step, release_step;   // gain change per sample, Q15
    int      hold_samples;
    int32_t  gain;                // Q15, 0..32768
    int      hold_left;
    bool     open;
} audio_gate_t;

// Sets the parameters; the gate's state (open or closed, the gain) carries over, so a change
// while talking does not click.
void audio_gate_config(audio_gate_t *g, int sample_rate, bool on, int level_dbfs,
                       int attack_ms, int hold_ms, int release_ms);
void audio_gate_reset(audio_gate_t *g);           // closed, silent: for when the mic opens

// Scales `buf` (n samples, a whole number of 1 ms blocks) by the gate's gain, deciding from
// `detect`, the same span of the conditioned mic. `buf` may be `detect`.
void audio_gate_apply(audio_gate_t *g, const int16_t *detect, int16_t *buf, int n);

bool audio_gate_is_open(const audio_gate_t *g);   // for the diagnostic line
