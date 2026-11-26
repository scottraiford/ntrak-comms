#pragma once

// I2S capture and playback, Opus encode/decode, jitter buffers, mixer,
// sidetone. One task, both directions, pinned to core 1. The logic is in
// audio_pipeline.c (host-tested against real libopus); this is the device
// entry point.

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "contracts/contracts.h"

#define AUDIO_TASK_CORE        1
#define AUDIO_TASK_PRIORITY   22
// libopus with VAR_ARRAYS keeps its scratch on this stack. Measured on the host
// at this exact configuration (24 kHz, 20 ms, 32 kbps, complexity 5, decode with
// concealment): 23.5 KB peak, an upper bound for 32-bit pointers. 32 KB leaves
// ~8 KB for call frames and logging. Confirm with uxTaskGetStackHighWaterMark
// on hardware; FreeRTOS's stack canary makes an overflow loud (docs/protocol.md).
#define AUDIO_TASK_STACK   (32 * 1024)

#define AUDIO_SAMPLE_RATE  24000      // super-wideband; docs/protocol.md
#define AUDIO_FRAME        480        // 20 ms
#define AUDIO_MIC_SLOT       1        // the I2S slot the headset mic arrives on: the ES8388's right channel, RIN1 (bench)
#define AUDIO_COMPLEXITY     0        // Opus encoder; bench: complexity 2 took 14.8 ms per 20 ms frame at 240 MHz (docs/protocol.md, "CPU budget")

// Mumble servers do not mix: each talker is a separate stream with its own
// stateful decoder. A fourth concurrent talker is dropped, not allocated for.
#define AUDIO_MAX_CONCURRENT_TALKERS 3

esp_err_t audio_start(const contracts_t *c);

// Safe to call before audio_start and from another task; applied each frame.
void audio_set_mic_muted(bool muted);          // the station's PTT gate
void audio_set_volume(uint8_t volume);         // 0..100
void audio_set_sidetone_db(int db);            // -60 = off. A handset with none feels dead.
void audio_set_bitrate(uint32_t bitrate);      // applies at the next frame; the server needs nothing
void audio_set_echo_cancel(bool on);           // off and on again starts it afresh
void audio_set_gate(bool on, int level_dbfs, int attack_ms, int hold_ms, int release_ms);   // the mic gate
