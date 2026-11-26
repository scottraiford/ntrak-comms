#pragma once

// The audio pipeline, platform-free. One instance, one thread, one call per
// 20 ms frame in each direction:
//
//   condition(mic) -> high-passed, echo removed, in place: what capture and render then see
//   capture(mic)  -> an encoded packet for the tx ring (unless muted)
//   receive(pkt)  -> per-talker jitter FIFO, with concealment for gaps
//   render(mic)   -> talkers mixed + sidetone (heard only while the mic is open, ramped at the edges), volume applied, for I2S
//
// Mumble servers do not mix: every talker arrives as its own stream with
// its own stateful decoder. Three slots; a fourth talker is dropped.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "audio_codec.h"
#include "audio_aec.h"
#include "contracts/audio_frame.h"

#define AP_MAX_TALKERS       3
#define AP_FIFO_MS         200      // per-talker PCM buffered
#define AP_PREFILL_MS       40      // play once this much has arrived (the jitter margin; a LAN needs little)
#define AP_MAX_PACKET_MS   120      // Opus's largest packet
#define AP_MAX_GAP_MS      120      // conceal a gap up to this; beyond it, resync
#define AP_TALKER_TIMEOUT_MS 1000   // a silent slot is freed after this

typedef struct {
    int     sample_rate;            // 24000
    int     frame_samples;          // 480 = 20 ms
    int     bitrate;
    int     complexity;
    int     sidetone_db;            // -60 = off
    uint8_t volume;                 // 0..100
    bool    echo_cancel;
    bool    gate;                   // the mic gate (audio_gate.h) and its settings
    int     gate_level_dbfs, gate_attack_ms, gate_hold_ms, gate_release_ms;
} audio_pipeline_cfg_t;

typedef struct audio_pipeline audio_pipeline_t;

// alloc_fast: internal RAM (codec state, decode scratch). alloc_slow: PSRAM
// (the jitter FIFOs, touched sequentially at frame rate). Host: both malloc.
audio_pipeline_t *audio_pipeline_create(const audio_codec_ops_t *codec, const audio_pipeline_cfg_t *cfg,
                                        void *(*alloc_fast)(size_t), void *(*alloc_slow)(size_t));
void audio_pipeline_destroy(audio_pipeline_t *p);

void audio_pipeline_set_mic_muted(audio_pipeline_t *p, bool muted);   // the station's PTT gate
void audio_pipeline_set_volume(audio_pipeline_t *p, uint8_t volume);
void audio_pipeline_set_sidetone_db(audio_pipeline_t *p, int db);
void audio_pipeline_set_bitrate(audio_pipeline_t *p, int bitrate);      // applies at the next frame; no reconnect
void audio_pipeline_set_echo_cancel(audio_pipeline_t *p, bool on);     // off and on again starts it afresh
// The mic gate on what is encoded (audio_gate.h): sidetone is made before it, so the talker always
// hears themself. A change applies at the next frame without closing an open gate.
void audio_pipeline_set_gate(audio_pipeline_t *p, bool on, int level_dbfs, int attack_ms, int hold_ms, int release_ms);
bool audio_pipeline_gate_open(const audio_pipeline_t *p);

// Encodes one frame of mic PCM. Returns true if `out` holds a packet to
// send. Muting produces one final packet with `last` set, then nothing.
// Conditions a captured frame in place before capture and render see it: a 4th-order
// Butterworth high-pass at AP_MIC_HPF_HZ, removing mains hum and rumble below the speech band;
// then the echo canceller (audio_aec.h), which subtracts what the earpiece put back into the mic.
// Sidetone is made from the result, so it carries the local talker and not the far end's echo.
void audio_pipeline_condition(audio_pipeline_t *p, int16_t *mic);
#define AP_MIC_HPF_HZ 200
int   audio_pipeline_echo_delay_ms(const audio_pipeline_t *p);   // -1 until found, or while off
float audio_pipeline_echo_erle_db(const audio_pipeline_t *p);

// Echo suppression by ducking, behind the canceller for what it leaves: while far-end audio has played in the last AP_DUCK_HOLD_MS (it
// reaches the mic through the earpiece, after the playback DMA's ~60 ms), the transmitted mic is
// cut by AP_DUCK_DB - unless the mic is louder than that far-end audio by AP_DUCK_TALK_DB, which
// is the local talker, not the echo. Sidetone is not ducked. Ramped per sample, never clicks.
#define AP_DUCK_DB        24
#define AP_DUCK_HOLD_MS  200
#define AP_DUCK_TALK_DB    0
bool audio_pipeline_ducking(const audio_pipeline_t *p);   // the last captured frame was ducked

bool audio_pipeline_capture(audio_pipeline_t *p, const int16_t *mic, audio_packet_t *out);

// One packet from the server (session, sequence, Opus data).
void audio_pipeline_receive(audio_pipeline_t *p, const audio_packet_t *pkt, uint32_t now_ms);

// One frame of output: every primed talker mixed, plus mic sidetone, times volume.
void audio_pipeline_render(audio_pipeline_t *p, const int16_t *mic, int16_t *out, uint32_t now_ms);

int audio_pipeline_active_talkers(const audio_pipeline_t *p);
