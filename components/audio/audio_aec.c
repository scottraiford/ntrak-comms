#include "audio_aec.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define HIST_LEN    8192          // reference samples kept, a power of two > AEC_MAX_DELAY_MS + taps + a frame at 24 kHz
#define ENV_LEN      512          // 1 ms envelope bins kept, a power of two > the longest lag + a frame
#define MAX_BINS      64          // envelope bins per frame
#define LAMBDA      0.995f        // the delay search's memory, per frame of far-end speech: ~4 s
#define RHO_MIN     0.25f         // a delay is believed at this normalised correlation (an echo: 0.5-0.9; chance: under 0.1)
#define WARM          25          // frames of far-end speech correlated before any delay is believed
#define SETTLE        10          // frames a delay must persist before the filter moves to it
#define FAR_FLOOR     33.0f       // mean |x| ~ -60 dBFS: below this the far end is silent
#define MU_MAX      0.5f          // the NLMS step, at most
#define RES_RISE    1.0046f       // the residual estimate's rise per bin while it is not being met: 20 dB a second
#define DT_RATIO    4.0f          // the mic this much louder than the echo gain explains is the local talker (6 dB)
#define DT_HANG        5          // bins adaptation stays off after that
#define DT_BINS        5          // the mic power judged over this many bins

struct aec {
    int      F, bin, nb;              // frame, 1 ms bin and bins per frame, in samples
    int      lag_min, lag_max;        // the delay search, in bins
    int16_t *hist;                    // reference ring (high-passed output)
    uint32_t ref_n, mic_n;            // samples written / processed
    float   *w;                       // the taps, oldest reference first
    float   *xw;                      // the frame's reference window, T+F-1 samples, oldest first, and a zero
    int16_t *e;                       // the frame's filtered mic, before the pass-through choice
    float   *renv, *corr;             // far-end envelope differences (ring); correlation per lag
    float    renv_last, menv_last;
    float    em, er;                  // the mic's and the far end's envelope-difference energies, on the search's memory
    uint32_t renv_n;
    int      far_frames;              // frames the far end stays "recent" for the delay search
    int      searched;                // frames correlated so far
    int      delay, cand, cand_frames;   // samples (-1: unknown); a different delay waiting to settle
    float    pe_s;                    // the last bins' error power
    float    res;                     // the echo left, as a fraction of the mic, tracked from below
    float    gain;                    // echo power over reference power, tracked from below
    float    pd_ring[DT_BINS];        // the mic's power, the last bins
    int      pd_i;
    int      dt_hang;                 // bins left with adaptation off: the local talker
    bool     pass;                    // the last frame passed the mic through
    float    see_s, sdd_s;            // the filter's output and the mic, frame energies smoothed
    float    erle_d, erle_e;
};

static void filter_reset(aec_t *a)
{
    memset(a->w, 0, AEC_TAPS * sizeof(float));
    a->pe_s = 0;
    a->res = 1.0f;
    a->gain = 16.0f;
    memset(a->pd_ring, 0, sizeof a->pd_ring);
    a->dt_hang = 0;
}

aec_t *aec_create(int sample_rate, int frame_samples, void *(*alloc_fast)(size_t), void *(*alloc_slow)(size_t))
{
    aec_t *a = calloc(1, sizeof *a);
    if (!a) return NULL;
    a->F = frame_samples;
    a->bin = sample_rate / 1000;
    a->nb = a->bin > 0 ? frame_samples / a->bin : 0;
    if (a->bin < 8 || frame_samples % a->bin || a->nb > MAX_BINS) { free(a); return NULL; }
    // The filter reads reference samples up to PRE ahead of the delay, for every sample of the
    // frame; only frames already played exist, so the shortest delay is PRE + a frame.
    a->lag_min = (AEC_PRE + frame_samples + a->bin - 1) / a->bin + 1;
    a->lag_max = AEC_MAX_DELAY_MS;
    a->hist = alloc_slow(HIST_LEN * sizeof(int16_t));
    a->renv = alloc_slow(ENV_LEN * sizeof(float));
    a->corr = alloc_slow((size_t)a->lag_max * sizeof(float));
    a->w = alloc_fast(AEC_TAPS * sizeof(float));
    a->xw = alloc_fast((size_t)(AEC_TAPS + frame_samples) * sizeof(float));
    a->e = alloc_fast((size_t)frame_samples * sizeof(int16_t));
    if (!a->hist || !a->renv || !a->corr || !a->w || !a->xw || !a->e) { aec_destroy(a); return NULL; }
    aec_reset(a);
    return a;
}

void aec_destroy(aec_t *a)
{
    if (!a) return;
    free(a->hist); free(a->renv); free(a->corr); free(a->w); free(a->xw); free(a->e);
    free(a);
}

void aec_reset(aec_t *a)
{
    memset(a->hist, 0, HIST_LEN * sizeof(int16_t));
    memset(a->renv, 0, ENV_LEN * sizeof(float));
    memset(a->corr, 0, (size_t)a->lag_max * sizeof(float));
    a->renv_last = a->menv_last = 0;
    a->em = a->er = 0;
    a->far_frames = 0;
    a->searched = 0;
    a->delay = -1; a->cand = -1; a->cand_frames = 0;
    a->pass = false;
    a->see_s = a->sdd_s = 0;
    a->erle_d = a->erle_e = 0;
    filter_reset(a);
}

// ---------------------------------------------------------------- reference

void aec_far(aec_t *a, const int16_t *far)
{
    bool active = false;
    for (int b = 0; b < a->nb; b++) {
        int32_t s = 0;
        for (int i = b * a->bin; i < (b + 1) * a->bin; i++) s += abs(far[i]);
        float env = (float)s / (float)a->bin;
        if (env > FAR_FLOOR) active = true;
        a->renv[a->renv_n++ & (ENV_LEN - 1)] = env - a->renv_last;     // onsets, not level
        a->renv_last = env;
    }
    // Far-end speech this frame is in the mic for up to the longest lag.
    if (active) a->far_frames = a->lag_max / a->nb + 2;
    else if (a->far_frames > 0) a->far_frames--;
}

void aec_played(aec_t *a, const int16_t *out)
{
    for (int i = 0; i < a->F; i++) a->hist[(a->ref_n + (uint32_t)i) & (HIST_LEN - 1)] = out[i];
    a->ref_n += (uint32_t)a->F;
}

int aec_delay_ms(const aec_t *a) { return a->delay < 0 ? -1 : a->delay / a->bin; }

float aec_erle_db(const aec_t *a)
{
    if (a->erle_e <= 0 || a->erle_d <= 0) return 0;
    return 10.0f * log10f(a->erle_d / a->erle_e);
}

// ---------------------------------------------------------------- delay search

static void delay_search(aec_t *a, const int16_t *mic)
{
    float dm[MAX_BINS];
    for (int b = 0; b < a->nb; b++) {
        int32_t s = 0;
        for (int i = b * a->bin; i < (b + 1) * a->bin; i++) s += abs(mic[i]);
        float env = (float)s / (float)a->bin;
        dm[b] = env - a->menv_last;
        a->menv_last = env;
    }
    if (a->far_frames <= 0) return;                          // nothing to find the echo of

    uint32_t b0 = a->mic_n / (uint32_t)a->bin;               // the frame's first bin; the reference has bins up to b0-1
    float sm = 0, sr = 0;
    for (int i = 0; i < a->nb; i++) {
        float r = a->renv[(b0 + (uint32_t)i - (uint32_t)a->lag_min) & (ENV_LEN - 1)];
        sm += dm[i] * dm[i]; sr += r * r;
    }
    a->em = LAMBDA * a->em + sm;
    a->er = LAMBDA * a->er + sr;
    float peak = 0;
    int best = -1;
    for (int L = a->lag_min; L < a->lag_max; L++) {
        float s = 0;
        for (int i = 0; i < a->nb; i++) s += dm[i] * a->renv[(b0 + (uint32_t)i - (uint32_t)L) & (ENV_LEN - 1)];
        float c = a->corr[L] = LAMBDA * a->corr[L] + s;
        if (c > peak) { peak = c; best = L; }
    }
    // Believed when the mic's onsets follow the far end's closely at one lag: a correlation
    // coefficient, so it does not depend on either level.
    if (++a->searched < WARM || best < 0 || peak < RHO_MIN * sqrtf(a->em * a->er)) return;

    int d = best * a->bin;
    if (a->delay >= 0 && abs(d - a->delay) <= 2 * a->bin) { a->cand_frames = 0; return; }   // the same delay, within the bins' error
    if (abs(d - a->cand) > 2 * a->bin) { a->cand = d; a->cand_frames = 0; }
    if (++a->cand_frames < SETTLE) return;
    a->delay = d;                                            // found, or moved: what the filter learned was at the old place
    a->cand = -1; a->cand_frames = 0;
    filter_reset(a);
}

// ---------------------------------------------------------------- the filter

void aec_process(aec_t *a, int16_t *mic)
{
    const int F = a->F, T = AEC_TAPS, B = a->bin;
    delay_search(a, mic);
    if (a->delay < 0) { a->mic_n += (uint32_t)F; return; }

    // The window: reference sample (mic sample - delay + PRE) is the newest tap.
    uint32_t start = a->mic_n - (uint32_t)a->delay + AEC_PRE - (uint32_t)(T - 1);
    float energy = 0;
    for (int j = 0; j < T + F - 1; j++) {
        float x = a->xw[j] = a->hist[(start + (uint32_t)j) & (HIST_LEN - 1)];
        energy += x * x;
    }
    a->xw[T + F - 1] = 0;                                    // read by the last sample's look at a next one
    a->mic_n += (uint32_t)F;
    bool far = energy >= (float)(T + F) * FAR_FLOOR * FAR_FLOOR;
    // Nothing played in the window and the crossfade settled: there is no echo to predict.
    if (!far && !a->pass) return;

    float px = 0, xpow[MAX_BINS + AEC_TAPS / 8] = { 0 };   // the window's power per 1 ms block (bins are at least 8 samples)
    for (int k = 0; k < T; k++) px += a->xw[k] * a->xw[k];
    for (int j = 0; j < T + F - 1; j++) xpow[j / B] += a->xw[j] * a->xw[j] / (float)B;   // per 1 ms block
    const float delta = (float)T * FAR_FLOOR * FAR_FLOOR;
    double see = 0, sdd = 0;                               // the filter's output and the mic, bins with the far end alone
    float y = 0;                                             // the echo predicted for the next sample
    for (int k = 0; k < T; k += 2) y += a->w[k] * a->xw[k] + a->w[k + 1] * a->xw[k + 1];
    for (int b0 = 0; b0 < F; b0 += B) {
        // Double talk, judged on this bin's mic before the filter sees it. The echo is the mean
        // reference power in reach times the path's gain; a mic well above that is someone
        // talking - over the last 5 ms (a pitch period or two, so voicing does not trip it), or
        // in this one bin by a wider margin (an onset). The gain is tracked from below - it falls
        // quickly and rises 3 dB a second - so the far end's pauses keep it honest while double
        // talk cannot drag it up.
        float pd = 0, xr = 0;
        for (int n = b0; n < b0 + B; n++) pd += (float)mic[n] * mic[n];
        pd /= (float)B;
        int q0 = b0 / B, q1 = (b0 + T - AEC_PRE + B - 2) / B;      // the reference whose echo lands in this bin
        for (int q = q0; q <= q1; q++) xr += xpow[q];
        xr /= (float)(q1 - q0 + 1);
        a->pd_ring[a->pd_i++ % DT_BINS] = pd;
        float pd5 = 0;
        for (int i = 0; i < DT_BINS; i++) pd5 += a->pd_ring[i];
        pd5 /= DT_BINS;
        if (px >= delta) {
            float r = pd5 / (xr + 1.0f);
            a->gain = r < a->gain ? 0.95f * a->gain + 0.05f * r : a->gain * 1.0007f;
            float echo = a->gain * xr + 100.0f * 100.0f;
            if (pd5 > DT_RATIO * echo || pd > 4.0f * DT_RATIO * echo) a->dt_hang = DT_HANG;
        }
        // The step: optimal NLMS steps by the residual echo's share of the error - near one
        // while the error is mostly echo still to learn, near zero while anything else is in it.
        // The residual is the echo expected in this bin times the share the filter has been
        // leaving where the far end spoke alone. So a talker too quiet for the test above still
        // slows the filter in proportion, which is what keeps double talk from unteaching it.
        bool alone = px >= delta && a->dt_hang == 0;             // the far end, and nobody here
        float mu = 0;
        if (alone) {
            float echo = a->gain * xr * (float)B;
            mu = 2.0f * MU_MAX * a->res * echo / (a->pe_s + (float)B * 100.0f);
            if (mu > MU_MAX) mu = MU_MAX;
        }
        if (a->dt_hang > 0) a->dt_hang--;
        float pe = 0, pdd = 0;
        for (int n = b0; n < b0 + B; n++) {
            const float *x = a->xw + n;
            float d = mic[n], e = d - y;
            // NLMS. The next sample's window is this one moved by one, so the pass that moves
            // the taps also predicts the next sample with them. Two sums, so the FPU is not
            // waiting on one chain.
            float y0 = 0, y1 = 0;
            float *w = a->w;
            if (mu > 0) {
                float g = mu * e / (px + delta);
                for (int k = 0; k < T; k += 2) {
                    float w0 = w[k] + g * x[k], w1 = w[k + 1] + g * x[k + 1];
                    w[k] = w0; w[k + 1] = w1;
                    y0 += w0 * x[k + 1]; y1 += w1 * x[k + 2];
                }
            } else {
                for (int k = 0; k < T; k += 2) { y0 += w[k] * x[k + 1]; y1 += w[k + 1] * x[k + 2]; }
            }
            y = y0 + y1;
            if (n + 1 < F) { px += x[T] * x[T] - x[0] * x[0]; if (px < 0) px = 0; }
            a->e[n] = (int16_t)(e > 32767.0f ? 32767 : e < -32768.0f ? -32768 : (int)lrintf(e));
            pe += e * e; pdd += d * d;
        }
        if (alone) {
            see += pe; sdd += pdd;
            float r = pe / (pdd + (float)B * 100.0f);
            a->res = r < a->res ? 0.9f * a->res + 0.1f * r : (a->res * RES_RISE > 1.0f ? 1.0f : a->res * RES_RISE);
        }
        a->pe_s = 0.5f * a->pe_s + 0.5f * pe;               // ~2 ms: a talker's onset cuts the step within a bin or two
    }

    // Never worse than the mic: a filter that adds energy is passed over, crossfaded, and one
    // that adds a lot has diverged and starts again. Judged only where the far end spoke alone -
    // under the local talker the two energies differ mostly by chance - and over ~100 ms.
    if (sdd > 0) {
        a->see_s = 0.8f * a->see_s + 0.2f * (float)see;
        a->sdd_s = 0.8f * a->sdd_s + 0.2f * (float)sdd;
        if (see > 4.0 * sdd && sdd > F * 100.0) filter_reset(a);
    }
    bool pass = a->see_s > a->sdd_s;
    for (int n = 0; n < F; n++) {
        float t = (float)n / (float)F;
        float fe = pass ? (a->pass ? 0.0f : 1.0f - t) : (a->pass ? t : 1.0f);
        mic[n] = (int16_t)lrintf(fe * a->e[n] + (1.0f - fe) * mic[n]);
    }
    a->pass = pass;
    if (sdd > 0) {
        a->erle_d = 0.98f * a->erle_d + 0.02f * (float)sdd;
        a->erle_e = 0.98f * a->erle_e + 0.02f * (float)(pass ? sdd : see);
    }
}
