#pragma once

// I2S capture and playback, Opus encode/decode, jitter buffer, mixer,
// sidetone. One task, both directions, pinned to core 1.

#include "esp_err.h"
#include "contracts/contracts.h"

#define AUDIO_TASK_CORE        1
#define AUDIO_TASK_PRIORITY   22
// libopus with VAR_ARRAYS wants 15-25 KB of stack inside the encode call.
#define AUDIO_TASK_STACK   (48 * 1024)

// Mumble servers do not mix: each talker is a separate stream with its own
// stateful decoder. A fourth concurrent talker is dropped, not allocated for.
#define AUDIO_MAX_CONCURRENT_TALKERS 3

esp_err_t audio_start(const contracts_t *c);

// Sidetone: a handset with none feels dead and users start shouting.
esp_err_t audio_set_sidetone_db(int db);
esp_err_t audio_set_mic_muted(bool muted);
