#include "audio_pipeline.h"
#include "audio_gate.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    bool     used, primed, ending, have_seq;
    uint32_t session;
    void    *dec;
    int16_t *fifo;
    int      head, count;
    uint16_t next_seq;
    uint32_t last_rx;
} talker_t;

struct audio_pipeline {
    audio_codec_ops_t    ops;
    audio_pipeline_cfg_t cfg;
    void    *enc;
    bool     muted, tail_sent;
    uint16_t seq;
    talker_t t[AP_MAX_TALKERS];
    int16_t *tmp;                   // decode scratch
    int32_t *mix;                   // frame accumulator
    int32_t  vol_q8, side_q8;
    int32_t  side_ramp;             // 0..256: the sidetone's gate, ramped one step per sample so it never clicks
    float    hpf_b[2][3], hpf_a[2][2], hpf_z[2][2];   // two biquad sections, transposed direct form II
    float    hpf_zf[2][2], hpf_zr[2][2];   // the same high-pass for the echo canceller: the far end, all that is played
    aec_t   *aec;
    bool     aec_on;
    int16_t *duck_buf;              // the ducked copy of the mic that is encoded
    int64_t  far_sq;                // the far-end mix's energy, the latest rendered frame
    int64_t  far_hold_sq;           // the loudest far-end frame still within AP_DUCK_HOLD_MS
    int      far_hold_frames;       // frames left in that hold
    int32_t  duck_q8, duck_gain;    // the ducked gain (Q8) and the gain now, ramped
    bool     ducked;
    audio_gate_t gate;
    int      fifo_samples, prefill_samples, max_decode, units_per_frame, samples_per_unit;
};

// -60 and below is off; 0 is unity; above 0 is clamped - sidetone never amplifies.
static int32_t db_to_q8(int db) { if (db > 0) db = 0; return db <= -60 ? 0 : (int32_t)(256.0f * powf(10.0f, db / 20.0f)); }

audio_pipeline_t *audio_pipeline_create(const audio_codec_ops_t *codec, const audio_pipeline_cfg_t *cfg,
                                        void *(*alloc_fast)(size_t), void *(*alloc_slow)(size_t))
{
    audio_pipeline_t *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->ops = *codec;
    p->cfg = *cfg;
    p->samples_per_unit = cfg->sample_rate / 100;            // Mumble sequence units are 10 ms
    p->units_per_frame = cfg->frame_samples / p->samples_per_unit;
    p->fifo_samples = cfg->sample_rate * AP_FIFO_MS / 1000;
    p->prefill_samples = cfg->sample_rate * AP_PREFILL_MS / 1000;
    p->max_decode = cfg->sample_rate * AP_MAX_PACKET_MS / 1000;
    p->vol_q8 = cfg->volume * 256 / 100;
    p->side_q8 = db_to_q8(cfg->sidetone_db);
    // 4th-order Butterworth high-pass: two sections, Q 0.5412 and 1.3066 (RBJ cookbook).
    static const float q[2] = { 0.5412f, 1.3066f };
    float w0 = 2.0f * 3.14159265f * AP_MIC_HPF_HZ / (float)cfg->sample_rate, cw = cosf(w0), sw = sinf(w0);
    for (int k = 0; k < 2; k++) {
        float alpha = sw / (2.0f * q[k]), a0 = 1.0f + alpha;
        p->hpf_b[k][0] = (1.0f + cw) / 2.0f / a0; p->hpf_b[k][1] = -(1.0f + cw) / a0; p->hpf_b[k][2] = p->hpf_b[k][0];
        p->hpf_a[k][0] = -2.0f * cw / a0;        p->hpf_a[k][1] = (1.0f - alpha) / a0;
    }
    p->muted = true;                                          // the mic is closed until the station opens it,
    p->tail_sent = true;                                      // and there is no transmission to terminate

    p->enc = p->ops.enc_create(cfg->sample_rate, cfg->bitrate, cfg->complexity, alloc_fast);
    p->tmp = alloc_fast((size_t)p->max_decode * sizeof(int16_t));
    p->duck_buf = alloc_fast((size_t)cfg->frame_samples * sizeof(int16_t));
    p->duck_q8 = (int32_t)(256.0f * powf(10.0f, -AP_DUCK_DB / 20.0f));
    p->duck_gain = 256;
    p->mix = alloc_fast((size_t)cfg->frame_samples * sizeof(int32_t));
    p->aec = aec_create(cfg->sample_rate, cfg->frame_samples, alloc_fast, alloc_slow);
    p->aec_on = cfg->echo_cancel;
    audio_gate_config(&p->gate, cfg->sample_rate, cfg->gate, cfg->gate_level_dbfs, cfg->gate_attack_ms, cfg->gate_hold_ms, cfg->gate_release_ms);
    audio_gate_reset(&p->gate);
    bool ok = p->enc && p->tmp && p->mix && p->duck_buf && p->aec;
    for (int i = 0; i < AP_MAX_TALKERS; i++) {
        p->t[i].dec = p->ops.dec_create(cfg->sample_rate, alloc_fast);
        p->t[i].fifo = alloc_slow((size_t)p->fifo_samples * sizeof(int16_t));
        ok = ok && p->t[i].dec && p->t[i].fifo;
    }
    if (!ok) { audio_pipeline_destroy(p); return NULL; }
    return p;
}

void audio_pipeline_destroy(audio_pipeline_t *p)
{
    if (!p) return;
    if (p->enc) p->ops.enc_destroy(p->enc);
    for (int i = 0; i < AP_MAX_TALKERS; i++) {
        if (p->t[i].dec) p->ops.dec_destroy(p->t[i].dec);
        free(p->t[i].fifo);
    }
    free(p->tmp);
    free(p->mix);
    free(p->duck_buf);
    aec_destroy(p->aec);
    free(p);
}

void audio_pipeline_set_mic_muted(audio_pipeline_t *p, bool muted)
{
    if (!muted) p->tail_sent = false;
    if (!muted && p->muted) audio_gate_reset(&p->gate);       // each transmission starts with the gate closed
    p->muted = muted;
}
void audio_pipeline_set_volume(audio_pipeline_t *p, uint8_t volume) { p->vol_q8 = (volume > 100 ? 100 : volume) * 256 / 100; }
void audio_pipeline_set_sidetone_db(audio_pipeline_t *p, int db) { p->side_q8 = db_to_q8(db); }
void audio_pipeline_set_bitrate(audio_pipeline_t *p, int bitrate)
{
    if (bitrate < 6000) bitrate = 6000;
    if (bitrate > 128000) bitrate = 128000;
    p->cfg.bitrate = bitrate;
    if (p->ops.enc_set_bitrate) p->ops.enc_set_bitrate(p->enc, bitrate);
}

void audio_pipeline_set_echo_cancel(audio_pipeline_t *p, bool on)
{
    if (on && !p->aec_on) aec_reset(p->aec);
    p->aec_on = on;
}

void audio_pipeline_set_gate(audio_pipeline_t *p, bool on, int level_dbfs, int attack_ms, int hold_ms, int release_ms)
{
    audio_gate_config(&p->gate, p->cfg.sample_rate, on, level_dbfs, attack_ms, hold_ms, release_ms);
}

bool audio_pipeline_gate_open(const audio_pipeline_t *p) { return audio_gate_is_open(&p->gate); }

int   audio_pipeline_echo_delay_ms(const audio_pipeline_t *p) { return p->aec_on ? aec_delay_ms(p->aec) : -1; }
float audio_pipeline_echo_erle_db(const audio_pipeline_t *p)  { return p->aec_on ? aec_erle_db(p->aec) : 0; }

// ---------------------------------------------------------------- capture

static void highpass(audio_pipeline_t *p, float z[2][2], int16_t *buf)
{
    for (int i = 0; i < p->cfg.frame_samples; i++) {
        float x = buf[i];
        for (int k = 0; k < 2; k++) {
            float y = p->hpf_b[k][0] * x + z[k][0];
            z[k][0] = p->hpf_b[k][1] * x - p->hpf_a[k][0] * y + z[k][1];
            z[k][1] = p->hpf_b[k][2] * x - p->hpf_a[k][1] * y;
            x = y;
        }
        buf[i] = (int16_t)(x > 32767.0f ? 32767 : x < -32768.0f ? -32768 : (int)lrintf(x));
    }
}

void audio_pipeline_condition(audio_pipeline_t *p, int16_t *mic)
{
    highpass(p, p->hpf_z, mic);
    if (p->aec_on) aec_process(p->aec, mic);
}

bool audio_pipeline_capture(audio_pipeline_t *p, const int16_t *mic, audio_packet_t *out)
{
    bool last = false;
    if (p->muted) {
        if (p->tail_sent) return false;
        p->tail_sent = true;                 // one closing frame carries the terminator bit
        last = true;
    }
    // Ducking: the far end has played recently and the mic is not clearly louder - it is echo.
    int F = p->cfg.frame_samples;
    int64_t mic_sq = 0;
    for (int i = 0; i < F; i++) mic_sq += (int64_t)mic[i] * mic[i];
    const double talk = pow(10.0, AP_DUCK_TALK_DB / 10.0);
    p->ducked = p->far_hold_frames > 0 && (double)mic_sq < talk * (double)p->far_hold_sq;
    int32_t target = p->ducked ? p->duck_q8 : 256;
    for (int i = 0; i < F; i++) {
        if (p->duck_gain < target) p->duck_gain++;
        else if (p->duck_gain > target) p->duck_gain--;
        p->duck_buf[i] = (int16_t)((mic[i] * p->duck_gain) >> 8);
    }
    audio_gate_apply(&p->gate, mic, p->duck_buf, F);       // decided on the mic itself, before ducking
    int n = p->ops.enc_encode(p->enc, p->duck_buf, F, out->data, AUDIO_MAX_ENCODED_BYTES);
    if (n <= 0) return false;
    out->session = 0;
    out->sequence = p->seq;
    out->len = (uint16_t)n;
    out->last = last;
    p->seq = (uint16_t)(p->seq + p->units_per_frame);
    return true;
}

// ---------------------------------------------------------------- talker FIFOs

static void fifo_push(audio_pipeline_t *p, talker_t *t, const int16_t *pcm, int n)
{
    if (n > p->fifo_samples) { pcm += n - p->fifo_samples; n = p->fifo_samples; }
    int overflow = t->count + n - p->fifo_samples;
    if (overflow > 0) { t->head = (t->head + overflow) % p->fifo_samples; t->count -= overflow; }
    int tail = (t->head + t->count) % p->fifo_samples;
    int first = p->fifo_samples - tail;
    if (first > n) first = n;
    memcpy(t->fifo + tail, pcm, (size_t)first * sizeof(int16_t));
    if (n > first) memcpy(t->fifo, pcm + first, (size_t)(n - first) * sizeof(int16_t));
    t->count += n;
}

static void fifo_pop(audio_pipeline_t *p, talker_t *t, int16_t *out, int n)
{
    int first = p->fifo_samples - t->head;
    if (first > n) first = n;
    memcpy(out, t->fifo + t->head, (size_t)first * sizeof(int16_t));
    if (n > first) memcpy(out + first, t->fifo, (size_t)(n - first) * sizeof(int16_t));
    t->head = (t->head + n) % p->fifo_samples;
    t->count -= n;
}

static void slot_free(talker_t *t) { t->used = false; t->count = 0; t->head = 0; t->primed = false; t->ending = false; t->have_seq = false; }

static talker_t *slot_for(audio_pipeline_t *p, uint32_t session, uint32_t now)
{
    for (int i = 0; i < AP_MAX_TALKERS; i++)
        if (p->t[i].used && p->t[i].session == session) return &p->t[i];
    talker_t *pick = NULL;
    for (int i = 0; i < AP_MAX_TALKERS && !pick; i++) if (!p->t[i].used) pick = &p->t[i];
    for (int i = 0; i < AP_MAX_TALKERS && !pick; i++)
        if (p->t[i].ending && p->t[i].count == 0) pick = &p->t[i];
    for (int i = 0; i < AP_MAX_TALKERS && !pick; i++)
        if ((uint32_t)(now - p->t[i].last_rx) > AP_TALKER_TIMEOUT_MS) pick = &p->t[i];
    if (!pick) return NULL;                                   // a fourth talker is dropped
    slot_free(pick);
    pick->used = true;
    pick->session = session;
    p->ops.dec_reset(pick->dec);
    return pick;
}

void audio_pipeline_receive(audio_pipeline_t *p, const audio_packet_t *pkt, uint32_t now)
{
    talker_t *t = slot_for(p, pkt->session, now);
    if (!t) return;
    if (t->have_seq) {
        int16_t d = (int16_t)(pkt->sequence - t->next_seq);
        if (d < 0) return;                                     // late or duplicate
        if (d > 0) {
            int gap = d * p->samples_per_unit;
            if (gap <= p->cfg.sample_rate * AP_MAX_GAP_MS / 1000) {
                int n = p->ops.dec_decode(t->dec, NULL, 0, p->tmp, gap);   // conceal
                if (n > 0) fifo_push(p, t, p->tmp, n);
            }                                                  // else: resync silently
        }
    }
    int n = p->ops.dec_nb_samples(t->dec, pkt->data, pkt->len);
    if (n <= 0 || n > p->max_decode) return;
    n = p->ops.dec_decode(t->dec, pkt->data, pkt->len, p->tmp, n);
    if (n <= 0) return;
    fifo_push(p, t, p->tmp, n);
    t->next_seq = (uint16_t)(pkt->sequence + n / p->samples_per_unit);
    t->have_seq = true;
    t->last_rx = now;
    t->ending = pkt->last;
}

// ---------------------------------------------------------------- render

static inline int16_t clip16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v; }

void audio_pipeline_render(audio_pipeline_t *p, const int16_t *mic, int16_t *out, uint32_t now)
{
    int F = p->cfg.frame_samples;
    memset(p->mix, 0, (size_t)F * sizeof(int32_t));
    for (int i = 0; i < AP_MAX_TALKERS; i++) {
        talker_t *t = &p->t[i];
        if (!t->used) continue;
        if (!t->primed && (t->count >= p->prefill_samples || (t->ending && t->count > 0))) t->primed = true;
        if (t->primed) {
            int n = t->count < F ? t->count : F;
            fifo_pop(p, t, p->tmp, n);
            for (int k = 0; k < n; k++) p->mix[k] += p->tmp[k];
            if (n < F) t->primed = false;                     // underrun: wait for the margin again
        }
        if (t->count == 0 && (t->ending || (uint32_t)(now - t->last_rx) > AP_TALKER_TIMEOUT_MS)) slot_free(t);
    }
    // The far end's level for ducking, before sidetone joins the mix; held for AP_DUCK_HOLD_MS.
    p->far_sq = 0;
    for (int k = 0; k < F; k++) p->far_sq += (int64_t)p->mix[k] * p->mix[k];
    // A peak that decays 1 dB per frame, so a loud word does not hold the bar high for long.
    const int64_t floor_sq = (int64_t)F * 33 * 33;                      // ~ -60 dBFS: silence is not far-end audio
    if (p->far_sq > floor_sq) p->far_hold_frames = AP_DUCK_HOLD_MS * p->cfg.sample_rate / 1000 / F;
    else if (p->far_hold_frames > 0) p->far_hold_frames--;
    p->far_hold_sq = p->far_hold_frames > 0 ? (p->far_sq > p->far_hold_sq * 79 / 100 ? p->far_sq : p->far_hold_sq * 79 / 100) : 0;
    if (p->aec_on) {                                          // the far end as it will be played, for the delay search
        for (int k = 0; k < F; k++) p->tmp[k] = clip16((p->mix[k] * p->vol_q8) >> 8);
        highpass(p, p->hpf_zf, p->tmp);
        aec_far(p->aec, p->tmp);
    }

    // Sidetone only while transmitting: hearing yourself is the sign you are on the
    // air. The gate ramps over 256 samples (~11 ms at 24 kHz) at each edge.
    int32_t target = p->muted ? 0 : 256;
    if (p->side_q8 > 0 && mic && (p->side_ramp > 0 || target > 0)) {
        for (int k = 0; k < F; k++) {
            if (p->side_ramp < target) p->side_ramp++;
            else if (p->side_ramp > target) p->side_ramp--;
            p->mix[k] += (((mic[k] * p->side_q8) >> 8) * p->side_ramp) >> 8;
        }
    } else p->side_ramp = target;
    for (int k = 0; k < F; k++) out[k] = clip16((p->mix[k] * p->vol_q8) >> 8);
    // The canceller's reference: all of it, sidetone included, high-passed as the mic will be.
    if (p->aec_on) {
        memcpy(p->tmp, out, (size_t)F * sizeof(int16_t));
        highpass(p, p->hpf_zr, p->tmp);
        aec_played(p->aec, p->tmp);
    }
}

bool audio_pipeline_ducking(const audio_pipeline_t *p) { return p->ducked; }

int audio_pipeline_active_talkers(const audio_pipeline_t *p)
{
    int n = 0;
    for (int i = 0; i < AP_MAX_TALKERS; i++) if (p->t[i].used) n++;
    return n;
}
