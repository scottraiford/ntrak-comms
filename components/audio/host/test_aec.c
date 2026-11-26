// The echo canceller against a simulated handset: synthetic speech played, coming back to the mic
// through a delay and a few milliseconds of echo path, over a noise floor, at times with a local
// talker. Checks that the delay is found; the echo is removed while the far end talks alone;
// double talk neither erases the local talker nor unteaches the filter; a slip in the delay and
// a change in the path are both re-learned; an echo louder than its reference is handled; and with
// no echo, or no far end, the mic is left alone.
#include "check.h"
#include "audio_aec.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define RATE 24000
#define F    480
#define BIN  (RATE / 1000)
#define SECONDS 40
#define N (SECONDS * RATE)

static uint32_t rng;
static float frand(void) { rng = rng * 1664525u + 1013904223u; return (float)(rng >> 8) / 16777216.0f; }   // 0..1

// Speech-like: syllables of a pulse train (100-200 Hz) through two formant resonators, 100-300 ms
// long, with gaps and the odd longer pause. Peakier than speech, which makes it the harder case.
static void speech(float *out, int n, uint32_t seed, float rms_target)
{
    rng = seed;
    int i = 0;
    while (i < n) {
        int dur = (int)((0.10f + 0.20f * frand()) * RATE), gap = (int)((0.03f + 0.12f * frand()) * RATE);
        if (frand() < 0.15f) gap += (int)(0.4f * RATE);
        float f0 = 100 + 100 * frand(), f1 = 300 + 500 * frand(), f2 = 900 + 1300 * frand();
        float r = 0.97f, c1 = 2 * r * cosf(2 * (float)M_PI * f1 / RATE), c2 = 2 * r * cosf(2 * (float)M_PI * f2 / RATE);
        float y1 = 0, y1b = 0, y2 = 0, y2b = 0, ph = 0;
        for (int k = 0; k < dur && i < n; k++, i++) {
            ph += f0 / RATE;
            float src = (ph >= 1 ? (ph -= 1, 1.0f) : 0.0f) + 0.05f * (frand() - 0.5f);
            float a = c1 * y1 - r * r * y1b + src; y1b = y1; y1 = a;
            float b = c2 * y2 - r * r * y2b + a;   y2b = y2; y2 = b;
            out[i] = b * sqrtf(sinf((float)M_PI * k / dur));
        }
        for (int k = 0; k < gap && i < n; k++, i++) out[i] = 0;
    }
    double s = 0;
    int act = 0;
    for (int k = 0; k < n; k++) if (out[k] != 0) { s += (double)out[k] * out[k]; act++; }
    float g = act ? rms_target / (float)sqrt(s / act) : 0;
    for (int k = 0; k < n; k++) out[k] *= g;
}

static float far[N], near[N], echo[N];
static int16_t played[N], mic[N], out[N];

// The handset: an echo path of ~3 ms (taps 6 samples apart) behind `delay`, times `gain`; from
// sample `at` on, `delay2` and `gain2` instead.
static void make_echo(int delay, float gain, int at, int delay2, float gain2)
{
    static const float h[] = { 0.0f, 0.35f, 0.6f, 0.2f, -0.3f, -0.25f, 0.1f, 0.15f, 0.05f, -0.08f, -0.04f, 0.03f };
    for (int t = 0; t < N; t++) {
        int d = t < at ? delay : delay2;
        float s = 0;
        for (int k = 0; k < (int)(sizeof h / sizeof h[0]); k++) { int j = t - d - 6 * k; if (j >= 0) s += h[k] * played[j]; }
        echo[t] = (t < at ? gain : gain2) * s;
    }
}

// Runs the canceller frame by frame over the whole signal, in the pipeline's order: the mic
// frame, then the frame about to be played.
static aec_t *run(void)
{
    aec_t *a = aec_create(RATE, F, malloc, malloc);
    CHECK(a != NULL);
    rng = 99;
    int clipped = 0;
    for (int t = 0; t < N; t++) {
        float m = echo[t] + near[t] + 20.0f * (frand() - 0.5f);                 // noise ~ -70 dBFS
        if (fabsf(m) > 32767) clipped++;
        mic[t] = (int16_t)(m > 32767 ? 32767 : m < -32768 ? -32768 : m);
    }
    CHECK(clipped == 0);                                                      // a clipped mic is not a linear echo
    for (int f = 0; f < N / F; f++) {
        memcpy(out + f * F, mic + f * F, F * sizeof(int16_t));
        aec_process(a, out + f * F);
        aec_far(a, played + f * F);
        aec_played(a, played + f * F);
    }
    return a;
}

// Echo removed over [s0, s1) seconds: the echo that arrived against what is left that is not
// the local talker, in dB.
static double erle(int s0, int s1)
{
    double e = 0, r = 0;
    for (int i = s0 * RATE; i < s1 * RATE; i++) {
        double res = out[i] - near[i];
        r += res * res; e += (double)echo[i] * echo[i];
    }
    return 10 * log10(e / (r + 1));
}

// The local talker over what is left of everything else, over [s0, s1) seconds, in dB.
static double kept(int s0, int s1)
{
    double sig = 0, err = 0;
    for (int i = s0 * RATE; i < s1 * RATE; i++) {
        double res = out[i] - near[i];
        err += res * res; sig += (double)near[i] * near[i];
    }
    return 10 * log10(sig / (err + 1));
}

int main(void)
{
    speech(far, N, 7, 1500);                                                 // ~ -27 dBFS while talking
    for (int i = 0; i < N; i++) played[i] = (int16_t)far[i];
    const int D = 1450;                                                       // ~60 ms, not on a bin boundary

    // ---- far end alone, then double talk in [20 s, 30 s), then alone again ----
    // The local talker is 4 dB over the echo: harder than the bench, where it was ~12 dB over.
    speech(near, N, 1234, 2000);
    for (int i = 0; i < N; i++) if (i < 20 * RATE || i >= 30 * RATE) near[i] = 0;
    make_echo(D, 1.0f, N, D, 1.0f);
    aec_t *a = run();
    int dm = aec_delay_ms(a);
    double e_early = erle(3, 5), e_single = erle(10, 20), e_dt = erle(22, 30), e_after = erle(30, 32), k_dt = kept(22, 30);
    printf("delay %d ms (true %.1f), ERLE 3-5 s %.0f dB, alone %.0f, double talk %.0f, after %.0f, local talker kept %.0f dB; ",
           dm, (double)D / BIN, e_early, e_single, e_dt, e_after, k_dt);
    CHECK(dm >= D / BIN - 2 && dm <= D / BIN + 3);
    CHECK(e_early > 30);                                                      // learned within ~3 s of far-end speech
    CHECK(e_single > 35);
    CHECK(e_dt > 25);                                                         // kept working through double talk,
    CHECK(e_after > 35);                                                      // was not unlearned by it,
    CHECK(k_dt > 25);                                                         // and left the local talker alone
    aec_destroy(a);
    for (int i = 0; i < N; i++) near[i] = 0;

    // ---- the delay slips by 20 ms at 15 s (a DMA underrun): found again, re-learned ----
    make_echo(D, 1.0f, 15 * RATE, D + 480, 1.0f);
    a = run();
    dm = aec_delay_ms(a);
    double e_slip = erle(25, 40);
    printf("after a slip: delay %d ms, ERLE %.0f dB; ", dm, e_slip);
    CHECK(dm >= (D + 480) / BIN - 2 && dm <= (D + 480) / BIN + 3);
    CHECK(e_slip > 35);
    aec_destroy(a);

    // ---- the path changes at 15 s (the handset shifts): louder, inverted, a little later ----
    make_echo(D, 1.0f, 15 * RATE, D + 7, -1.8f);
    a = run();
    double e_moved = erle(20, 40);
    printf("after the path changed: ERLE %.0f dB; ", e_moved);
    CHECK(e_moved > 35);
    aec_destroy(a);

    // ---- an echo 5 dB louder than its reference (the analog gains) ----
    make_echo(D, 1.8f, N, D, 1.8f);
    a = run();
    double e_loud = erle(10, 40);
    printf("echo +5 dB: ERLE %.0f dB; ", e_loud);
    CHECK(e_loud > 30);
    aec_destroy(a);

    // ---- no echo at all (a sealed headset), the local talker throughout: left alone ----
    speech(near, N, 1234, 2000);
    make_echo(D, 0.0f, N, D, 0.0f);
    a = run();
    double k_none = kept(2, 40);
    printf("no echo: delay %d, local talker kept %.0f dB; ", aec_delay_ms(a), k_none);
    CHECK(aec_delay_ms(a) == -1);
    CHECK(k_none > 40);                                                       // only the noise floor differs
    aec_destroy(a);

    // ---- no far end: the mic passes untouched ----
    memset(played, 0, sizeof played);
    make_echo(D, 1.0f, N, D, 1.0f);
    a = run();
    CHECK(aec_delay_ms(a) == -1);
    CHECK(memcmp(out, mic, sizeof out) == 0);
    aec_destroy(a);

    DONE();
}
