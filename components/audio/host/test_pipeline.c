// The pipeline against real libopus: tone in, packets out, packets back in
// as another talker, audio out. Checks prefill latency, loss concealment,
// mixing, the slot limit, the PTT tail packet, sidetone and volume.
#include "check.h"
#include "audio_pipeline.h"
#include "opus.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

extern const audio_codec_ops_t audio_codec_libopus;

#define RATE 24000
#define F    480

static int16_t tone[F * 64];
static void make_tone(double hz, int amp) { for (int i = 0; i < F * 64; i++) tone[i] = (int16_t)(amp * sin(2 * M_PI * hz * i / RATE)); }
static double rms(const int16_t *x, int n) { double s = 0; for (int i = 0; i < n; i++) s += (double)x[i] * x[i]; return sqrt(s / n); }

static audio_pipeline_t *make(int sidetone_db, int volume)
{
    audio_pipeline_cfg_t cfg = { .sample_rate = RATE, .frame_samples = F, .bitrate = 32000, .complexity = 5,
                                 .sidetone_db = sidetone_db, .volume = (uint8_t)volume };
    audio_pipeline_t *p = audio_pipeline_create(&audio_codec_libopus, &cfg, malloc, malloc);
    CHECK(p != NULL);
    return p;
}

// Encode `n` frames of the tone through one pipeline, as packets from `session`.
// A talker's frames: the encoder is opened first, as the station would before any packet flows.
static int encode_frames(audio_pipeline_t *enc, audio_packet_t *pkts, int n, uint32_t session)
{
    audio_pipeline_set_mic_muted(enc, false);
    int got = 0;
    for (int i = 0; i < n; i++) {
        if (audio_pipeline_capture(enc, tone + (size_t)i * F, &pkts[got])) { pkts[got].session = session; got++; }
    }
    return got;
}

int main(void)
{
    printf("libopus %s: encoder state %d B, decoder state %d B (x%d) -> ",
           opus_get_version_string(), opus_encoder_get_size(1), opus_decoder_get_size(1), AP_MAX_TALKERS);
    make_tone(440, 8000);
    static int16_t out[F];
    static int16_t silence[F];
    static audio_packet_t pkts[64];
    const double TONE_RMS = 8000 / sqrt(2);

    // ---- idle: nothing in, nothing out ----
    audio_pipeline_t *p = make(-60, 100);
    audio_pipeline_render(p, silence, out, 0);
    CHECK(rms(out, F) == 0);
    CHECK(audio_pipeline_active_talkers(p) == 0);

    // ---- capture: 20 ms frames, sequence in 10 ms units, no packets while muted except the tail ----
    audio_pipeline_t *enc = make(-60, 100);
    CHECK(!audio_pipeline_capture(enc, tone, &pkts[0]));          // closed from birth: not even a tail
    audio_pipeline_set_mic_muted(enc, false);
    int n = encode_frames(enc, pkts, 4, 7);
    CHECK(n == 4);
    CHECK(pkts[0].sequence == 0 && pkts[1].sequence == 2 && pkts[3].sequence == 6);
    CHECK(pkts[0].len > 10 && pkts[0].len < 200 && !pkts[0].last);
    audio_pipeline_set_mic_muted(enc, true);
    CHECK(audio_pipeline_capture(enc, tone, &pkts[4]) && pkts[4].last && pkts[4].sequence == 8);
    CHECK(!audio_pipeline_capture(enc, tone, &pkts[5]));
    CHECK(!audio_pipeline_capture(enc, tone, &pkts[5]));
    audio_pipeline_set_mic_muted(enc, false);
    CHECK(audio_pipeline_capture(enc, tone, &pkts[5]) && !pkts[5].last && pkts[5].sequence == 10);

    // ---- one talker, packets arriving one per frame: 40 ms prefill, then audio, then silence after `last` ----
    audio_pipeline_destroy(enc); enc = make(-60, 100);
    n = encode_frames(enc, pkts, 12, 7);
    pkts[11].last = true;
    int audible = 0, first_audible = -1;
    for (int i = 0; i < 20; i++) {
        if (i < 12) audio_pipeline_receive(p, &pkts[i], (uint32_t)(i * 20));
        audio_pipeline_render(p, silence, out, (uint32_t)(i * 20));
        if (rms(out, F) > TONE_RMS * 0.3) { audible++; if (first_audible < 0) first_audible = i; }
    }
    CHECK(first_audible == 1);                      // primed once 2 packets (40 ms) had arrived
    CHECK(audible == 12);                           // every encoded frame came out, none dropped
    CHECK(audio_pipeline_active_talkers(p) == 0);   // freed after `last` drained

    // ---- loss: one packet missing inside a burst is concealed, not a hole ----
    n = encode_frames(enc, pkts, 16, 8);
    int silent_inside = 0;
    for (int i = 0; i < 24; i++) {
        if (i < 16 && i != 8) audio_pipeline_receive(p, &pkts[i], (uint32_t)(1000 + i * 20));
        audio_pipeline_render(p, silence, out, (uint32_t)(1000 + i * 20));
        if (i >= 3 && i < 17 && rms(out, F) < TONE_RMS * 0.2) silent_inside++;
    }
    CHECK(silent_inside == 0);

    // ---- late and duplicate packets are ignored ----
    audio_pipeline_destroy(p); p = make(-60, 100);
    n = encode_frames(enc, pkts, 6, 9);
    for (int i = 0; i < 6; i++) audio_pipeline_receive(p, &pkts[i], 0);
    audio_pipeline_receive(p, &pkts[2], 0);         // duplicate
    int frames_out = 0;
    for (int i = 0; i < 12; i++) { audio_pipeline_render(p, silence, out, (uint32_t)(i * 20)); if (rms(out, F) > TONE_RMS * 0.3) frames_out++; }
    CHECK(frames_out == 6);

    // ---- two talkers mix; a fourth is dropped ----
    audio_pipeline_destroy(p); p = make(-60, 100);
    make_tone(440, 4000);
    n = encode_frames(enc, pkts, 8, 11);
    for (int i = 0; i < 8; i++) { audio_packet_t q = pkts[i]; audio_pipeline_receive(p, &q, 0); q.session = 12; audio_pipeline_receive(p, &q, 0); q.session = 13; audio_pipeline_receive(p, &q, 0); q.session = 14; audio_pipeline_receive(p, &q, 0); }
    CHECK(audio_pipeline_active_talkers(p) == 3);
    audio_pipeline_render(p, silence, out, 0);
    double three = rms(out, F);
    CHECK(three > (4000 / sqrt(2)) * 2.0);          // three identical streams sum coherently
    CHECK(three < 32767);

    // ---- sidetone: only while transmitting, ramped at both edges; then volume ----
    make_tone(440, 8000);
    audio_pipeline_destroy(p); p = make(-6, 100);
    audio_pipeline_render(p, tone, out, 0);
    CHECK(rms(out, F) == 0);                                      // mic closed: no sidetone at all
    audio_pipeline_set_mic_muted(p, false);
    audio_pipeline_render(p, tone, out, 0);
    double ramp_in = rms(out, F);
    CHECK(ramp_in > TONE_RMS * 0.15 && ramp_in < TONE_RMS * 0.45); // the first frame fades in
    audio_pipeline_render(p, tone, out, 0);
    double side = rms(out, F);
    CHECK(side > TONE_RMS * 0.40 && side < TONE_RMS * 0.60);   // -6 dB ~ 0.5, fully open
    audio_pipeline_set_mic_muted(p, true);
    audio_pipeline_render(p, tone, out, 0);
    double ramp_out = rms(out, F);
    CHECK(ramp_out > TONE_RMS * 0.15 && ramp_out < TONE_RMS * 0.45); // and fades out
    audio_pipeline_render(p, tone, out, 0);
    CHECK(rms(out, F) == 0);                                      // silent once closed
    audio_pipeline_set_mic_muted(p, false);
    audio_pipeline_render(p, tone, out, 0);                       // reopen and let the ramp finish
    audio_pipeline_set_sidetone_db(p, -60);
    audio_pipeline_render(p, tone, out, 0);
    CHECK(rms(out, F) == 0);
    audio_pipeline_set_sidetone_db(p, +12);                        // clamped to unity, never a gain
    audio_pipeline_render(p, tone, out, 0);
    CHECK(fabs(rms(out, F) - TONE_RMS) < TONE_RMS * 0.05);
    audio_pipeline_set_sidetone_db(p, 0);
    audio_pipeline_set_volume(p, 0);
    audio_pipeline_render(p, tone, out, 0);
    CHECK(rms(out, F) == 0);
    audio_pipeline_set_volume(p, 50);
    audio_pipeline_render(p, tone, out, 0);
    CHECK(fabs(rms(out, F) - TONE_RMS * 0.5) < TONE_RMS * 0.05);

    // ---- a long, high-bitrate packet from a desktop peer (60 ms at 128 kbps, ~960 bytes) decodes ----
    {
        OpusEncoder *big = opus_encoder_create(RATE, 1, OPUS_APPLICATION_VOIP, NULL);
        opus_encoder_ctl(big, OPUS_SET_BITRATE(128000));
        opus_encoder_ctl(big, OPUS_SET_VBR(0));
        audio_packet_t q = { .session = 21, .sequence = 0 };
        make_tone(440, 8000);
        int len = opus_encode(big, tone, 3 * F, q.data, AUDIO_MAX_ENCODED_BYTES);
        CHECK(len > 512 && len <= AUDIO_MAX_ENCODED_BYTES);        // would have been truncated at 256
        q.len = (uint16_t)len; q.last = true;
        audio_pipeline_destroy(p); p = make(-60, 100);
        audio_pipeline_receive(p, &q, 0);
        int heard = 0;
        for (int i = 0; i < 4; i++) { audio_pipeline_render(p, silence, out, (uint32_t)i * 20); if (rms(out, F) > TONE_RMS * 0.3) heard++; }
        CHECK(heard == 3);                                          // 60 ms = three frames of audio
        opus_encoder_destroy(big);
    }

    // ---- bitrate changes apply between frames: packets shrink and grow ----
    make_tone(440, 8000);
    audio_pipeline_destroy(enc); enc = make(-60, 100);
    audio_pipeline_set_mic_muted(enc, false);
    double avg[3]; int rates[3] = { 32000, 8000, 64000 };
    for (int r = 0; r < 3; r++) {
        audio_pipeline_set_bitrate(enc, rates[r]);
        long total = 0; int got = 0;
        for (int i = 0; i < 25; i++) { audio_packet_t q; if (audio_pipeline_capture(enc, tone + (size_t)(i % 60) * F, &q)) { if (i >= 5) { total += q.len; got++; } } }
        avg[r] = (double)total / got;
    }
    CHECK(avg[1] < avg[0] * 0.6);                   // 8 kbps packets are much smaller than 32 kbps
    CHECK(avg[2] > avg[0] * 1.3);                   // 64 kbps packets are larger

    audio_pipeline_destroy(p);
    audio_pipeline_destroy(enc);
    // ---- the mic high-pass: mains hum out, speech in ----
    {
        audio_pipeline_t *hp = make(-60, 100);
        static int16_t fr[F];
        double gain[3]; const int hz[3] = { 60, 120, 1000 };
        for (int k = 0; k < 3; k++) {
            audio_pipeline_destroy(hp); hp = make(-60, 100);
            double in = 0, outp = 0;
            for (int f = 0; f < 50; f++) {                            // 1 s; the last half is measured
                for (int i = 0; i < F; i++) fr[i] = (int16_t)(8000 * sin(2 * M_PI * hz[k] * (f * F + i) / (double)RATE));
                double si = 0; for (int i = 0; i < F; i++) si += (double)fr[i] * fr[i];
                audio_pipeline_condition(hp, fr);
                double so = 0; for (int i = 0; i < F; i++) so += (double)fr[i] * fr[i];
                if (f >= 25) { in += si; outp += so; }
            }
            gain[k] = 10 * log10(outp / in);
        }
        CHECK(gain[0] < -35);                                          // 60 Hz hum: gone
        CHECK(gain[1] < -15);                                          // 120 Hz: well down
        CHECK(gain[2] > -0.5 && gain[2] < 0.5);                        // speech: untouched
        audio_pipeline_destroy(hp);
    }
    // ---- ducking: echo of the far end is cut, the local talker and a quiet channel are not ----
    {
        make_tone(440, 8000);
        audio_pipeline_t *far = make(-60, 100);                       // the far end's encoder
        audio_pipeline_set_mic_muted(far, false);
        audio_pipeline_t *st = make(-60, 100);                        // the station: plays the far end, sends its mic
        audio_pipeline_set_mic_muted(st, false);
        OpusDecoder *chk; int e; chk = opus_decoder_create(RATE, 1, &e);
        static int16_t mic[F], dec[F * 6];
        audio_packet_t q;
        double sent[3];                                               // echo, local talker, no far end
        for (int phase = 0; phase < 3; phase++) {
            double sq = 0; int cnt = 0;
            for (int f = 0; f < 30; f++) {
                if (phase < 2 && audio_pipeline_capture(far, tone + (size_t)(f % 60) * F, &q)) { q.session = 99; audio_pipeline_receive(st, &q, (uint32_t)(f * 20 + phase * 1000)); }
                // the mic: the far end's tone 20 dB down (echo), or a local voice at full level
                for (int i = 0; i < F; i++) mic[i] = phase == 1 ? (int16_t)(12000 * sin(2 * M_PI * 700 * i / (double)RATE)) : (int16_t)(tone[(f % 60) * F + i] / 10);
                if (audio_pipeline_capture(st, mic, &q) && f >= 10) {
                    int n = opus_decode(chk, q.data, q.len, dec, F * 6, 0);
                    for (int i = 0; i < n; i++) { sq += (double)dec[i] * dec[i]; cnt++; }
                }
                audio_pipeline_render(st, mic, out, (uint32_t)(f * 20 + phase * 1000));
            }
            sent[phase] = 10 * log10(sq / (cnt ? cnt : 1) / (32768.0 * 32768.0) + 1e-12);
            if (phase == 1) for (int f = 0; f < 20; f++) audio_pipeline_render(st, mic, out, (uint32_t)(1700 + f * 20));   // let the far end go quiet
        }
        CHECK(sent[0] < sent[2] - 15);                                // the echo leaves 15+ dB quieter than without a far end
        CHECK(sent[1] > sent[2] + 5);                                 // the local talker still goes through, at full level
        opus_decoder_destroy(chk);
        audio_pipeline_destroy(far); audio_pipeline_destroy(st);
    }
    // ---- the echo canceller in place: the earpiece leaks into the mic 60 ms later; condition()
    //      removes it, sidetone and all, and with it switched off does not ----
    {
        static int16_t talk[F * 400];                                 // syllables of a buzzy voice, 8 s, irregular as speech is
        uint32_t seed = 5;
        for (int i = 0; i < F * 400;) {
            seed = seed * 1664525u + 1013904223u;
            int len = RATE / 10 + (int)(seed >> 20) % (RATE / 5), gap = RATE / 30 + (int)(seed >> 12) % (RATE / 8);
            double f0 = 100 + (seed >> 26);
            for (int k = 0; k < len + gap && i < F * 400; k++, i++) {
                double v = 0;
                if (k < len) for (int h = 1; h <= 8; h++) v += sin(2 * M_PI * f0 * h * k / RATE) / h;
                talk[i] = (int16_t)(k < len ? 4000 * sin(M_PI * k / len) * v : 0);
            }
        }
        double removed[2];
        for (int on = 1; on >= 0; on--) {
            audio_pipeline_t *far = make(-60, 100);
            audio_pipeline_set_mic_muted(far, false);
            audio_pipeline_t *st = make(-12, 100);                    // sidetone on: it is in the echo too
            audio_pipeline_set_echo_cancel(st, on);
            audio_pipeline_set_mic_muted(st, false);
            static int16_t played[F * 400], mic[F];
            const int D = 3 * F + 37;                                 // the DMA's frames plus a little acoustics
            double raw = 0, left = 0;
            audio_packet_t q;
            for (int f = 0; f < 400; f++) {
                if (audio_pipeline_capture(far, talk + (size_t)f * F, &q)) { q.session = 7; audio_pipeline_receive(st, &q, (uint32_t)f * 20); }
                for (int i = 0; i < F; i++) { int t = f * F + i - D; mic[i] = t >= 0 ? (int16_t)(played[t] / 2) : 0; }
                double r = 0; for (int i = 0; i < F; i++) r += (double)mic[i] * mic[i];
                audio_pipeline_condition(st, mic);
                double l = 0; for (int i = 0; i < F; i++) l += (double)mic[i] * mic[i];
                if (f >= 200) { raw += r; left += l; }                // after 4 s of far-end speech
                audio_pipeline_capture(st, mic, &q);
                audio_pipeline_render(st, mic, played + (size_t)f * F, (uint32_t)f * 20);
            }
            removed[on] = 10 * log10(raw / (left + 1));
            if (on) CHECK(abs(audio_pipeline_echo_delay_ms(st) - D * 1000 / RATE) <= 2);
            else CHECK(audio_pipeline_echo_delay_ms(st) == -1);
            audio_pipeline_destroy(far); audio_pipeline_destroy(st);
        }
        printf("echo removed %.0f dB (off: %.1f dB) -> ", removed[1], removed[0]);
        CHECK(removed[0] < 6);                                        // off: the high-pass alone, on the buzz's lowest harmonics
        CHECK(removed[1] > removed[0] + 20);
    }
    DONE();
}
