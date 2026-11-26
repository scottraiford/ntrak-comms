// The mic gate: off passes the mic untouched; on, quiet is silenced, speech-level sound opens it
// within the attack time without a jump, hold bridges a gap, release closes it within the release
// time, the 3 dB hysteresis keeps a level just under the trigger from closing it, and a change of
// settings while open does not reset it.
#include "check.h"
#include "audio_gate.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define RATE 24000
#define MS   (RATE / 1000)

// A 1 kHz tone at `dbfs` RMS: one whole cycle per 1 ms block, so every block measures the same.
static void tone(int16_t *b, int n, double dbfs, int *phase)
{
    double a = 32768.0 * pow(10.0, dbfs / 20.0) * sqrt(2.0);
    for (int i = 0; i < n; i++, (*phase)++) b[i] = (int16_t)lrint(a * sin(2 * M_PI * 1000.0 * *phase / RATE));
}

static int max_abs(const int16_t *b, int n) { int m = 0; for (int i = 0; i < n; i++) if (abs(b[i]) > m) m = abs(b[i]); return m; }

int main(void)
{
    static int16_t in[RATE], out[RATE];
    audio_gate_t g = { 0 };
    int ph = 0;

    // ---- off: untouched ----
    audio_gate_config(&g, RATE, false, -40, 2, 300, 150);
    audio_gate_reset(&g);
    tone(in, 480, -60, &ph);
    memcpy(out, in, sizeof in);
    audio_gate_apply(&g, in, out, 480);
    CHECK(memcmp(in, out, 480 * sizeof *in) == 0);

    // ---- on: quiet stays silent ----
    audio_gate_config(&g, RATE, true, -40, 2, 300, 150);
    audio_gate_reset(&g);
    tone(in, 480, -55, &ph);
    memcpy(out, in, sizeof in);
    audio_gate_apply(&g, in, out, 480);
    CHECK(max_abs(out, 480) == 0 && !audio_gate_is_open(&g));

    // ---- speech level opens it: full gain after the attack, rising no faster than the attack ----
    tone(in, 480, -20, &ph);
    memcpy(out, in, sizeof in);
    audio_gate_apply(&g, in, out, 480);
    CHECK(audio_gate_is_open(&g));
    CHECK(memcmp(in + 2 * MS + 1, out + 2 * MS + 1, (480 - 2 * MS - 1) * sizeof *in) == 0);   // open by 2 ms
    double worst = 0;                                  // the gain's rise per sample, from out/in
    for (int i = 1; i < 2 * MS; i++)
        if (abs(in[i]) > 1000 && abs(in[i - 1]) > 1000) {
            double d = (double)out[i] / in[i] - (double)out[i - 1] / in[i - 1];
            if (d > worst) worst = d;
        }
    CHECK(worst < 2.0 / (2 * MS));                     // ~1/48 per sample: a ramp, not a step

    // ---- hold bridges a 200 ms gap; then release closes it within 150 ms ----
    tone(in, 200 * MS, -60, &ph);
    memcpy(out, in, sizeof in);
    audio_gate_apply(&g, in, out, 200 * MS);
    CHECK(memcmp(in, out, 200 * MS * sizeof *in) == 0);   // still open: the gap passes as it is
    tone(in, 300 * MS, -60, &ph);
    memcpy(out, in, sizeof in);
    audio_gate_apply(&g, in, out, 300 * MS);
    CHECK(!audio_gate_is_open(&g));
    CHECK(max_abs(out + (100 + 150 + 1) * MS, 300 * MS - (100 + 150 + 1) * MS) == 0);   // hold 300 then release 150
    CHECK(max_abs(out, 100 * MS) > 0);                     // the rest of the hold still passed

    // ---- a short hold closes in the same gap ----
    audio_gate_config(&g, RATE, true, -40, 2, 50, 20);
    tone(in, 100 * MS, -20, &ph); memcpy(out, in, sizeof in); audio_gate_apply(&g, in, out, 100 * MS);
    tone(in, 200 * MS, -60, &ph); memcpy(out, in, sizeof in); audio_gate_apply(&g, in, out, 200 * MS);
    CHECK(max_abs(out + (50 + 20 + 1) * MS, 200 * MS - (50 + 20 + 1) * MS) == 0);

    // ---- hysteresis: 1 dB under the trigger stays open after the hold; 4 dB under closes ----
    tone(in, 100 * MS, -20, &ph); memcpy(out, in, sizeof in); audio_gate_apply(&g, in, out, 100 * MS);
    tone(in, 300 * MS, -41, &ph); memcpy(out, in, sizeof in); audio_gate_apply(&g, in, out, 300 * MS);
    CHECK(audio_gate_is_open(&g) && memcmp(in, out, 300 * MS * sizeof *in) == 0);
    tone(in, 300 * MS, -44, &ph); memcpy(out, in, sizeof in); audio_gate_apply(&g, in, out, 300 * MS);
    CHECK(!audio_gate_is_open(&g));

    // ---- a change of settings while open keeps it open: no click ----
    tone(in, 100 * MS, -20, &ph); memcpy(out, in, sizeof in); audio_gate_apply(&g, in, out, 100 * MS);
    audio_gate_config(&g, RATE, true, -35, 5, 400, 200);
    tone(in, 20 * MS, -20, &ph); memcpy(out, in, sizeof in); audio_gate_apply(&g, in, out, 20 * MS);
    CHECK(audio_gate_is_open(&g) && memcmp(in, out, 20 * MS * sizeof *in) == 0);

    // ---- the mic opening again starts it closed ----
    audio_gate_reset(&g);
    tone(in, 10 * MS, -60, &ph); memcpy(out, in, sizeof in); audio_gate_apply(&g, in, out, 10 * MS);
    CHECK(max_abs(out, 10 * MS) == 0);

    printf("gate: ");
    DONE();
}
