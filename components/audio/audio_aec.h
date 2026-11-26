#pragma once

// A short-tail acoustic echo canceller, platform-free. A handset's earpiece sits a few centimetres
// from its mic, so the far end's voice comes back after a fixed delay (the playback and capture
// DMA, ~60 ms, constant because both run on one I2S clock) through an echo path a few
// milliseconds long. An NLMS filter of AEC_TAPS taps, placed at that delay, learns the path and
// subtracts its prediction of the echo from the mic.
//
//   - The delay is found from the far end's speech: the onsets in the far end's envelope are
//     cross-correlated with the mic's, over 1 ms bins up to AEC_MAX_DELAY_MS. Nothing is played
//     at boot to measure it, and a DMA slip that moves it is found again the same way.
//   - Double talk does not unteach it. Adaptation stops in any 1 ms bin where the mic is well
//     over the echo the reference explains (the local talker), and elsewhere the step is the
//     residual echo's expected share of the error - large while the error is mostly echo still
//     to learn, small while anything else is in it, such as a talker too quiet to detect.
//   - Nothing is made worse: if the filter's output has more energy than the mic where the far
//     end spoke alone, the mic is passed through instead, crossfaded.
//
// The reference is what was played, sidetone included, high-passed like the mic so the filter
// does not have to model the mic's high-pass. Ducking (audio_pipeline.h) runs on the result.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AEC_TAPS          128     // 5.3 ms of echo path at 24 kHz; even
#define AEC_PRE            32     // of which before the estimated delay: the estimate's 1 ms bins
#define AEC_MAX_DELAY_MS  250

typedef struct aec aec_t;

// alloc_fast: the taps and the frame's reference window (the inner loop). alloc_slow: the
// reference history and the delay search.
aec_t *aec_create(int sample_rate, int frame_samples, void *(*alloc_fast)(size_t), void *(*alloc_slow)(size_t));
void aec_destroy(aec_t *a);
void aec_reset(aec_t *a);                       // forget the path and the delay

// Per frame, in this order: the mic frame, then the far end's part of the frame about to be
// played, then the whole frame as played. Both of the latter high-passed as the mic is: the
// filter then need not model the high-pass, and the delay search compares like with like.
void aec_process(aec_t *a, int16_t *mic);       // echo removed, in place
void aec_far(aec_t *a, const int16_t *far);     // the talkers mixed, without sidetone
void aec_played(aec_t *a, const int16_t *out);  // all of it

int   aec_delay_ms(const aec_t *a);             // -1 until found
float aec_erle_db(const aec_t *a);              // echo removed while the far end talked, recent average
