#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "server_core/server.h"

// The board's speaker (BOARD_SPEAKER), the page's "PA system": it plays the
// channels ticked on that card. The core hands every frame heard in them to
// speaker_voice (srv_ops_t.monitor);
// a task of its own decodes and mixes them with the stations' own jitter buffer
// and mixer (components/audio/audio_pipeline.c, three talkers at once) and writes
// 20 ms at a time to the codec, which paces it. The amplifier is on only while a
// channel is monitored. The card's channels and volume are kept in NVS
// (namespace "pa") and put back at boot by speaker_restore.
#define SPEAKER_TASK_STACK  20480     // libopus decodes on it; free bytes in the "off" line
#define SPEAKER_TASK_PRIO   8         // above voice: an underrun is heard, a 3 ms delay to relaying is not
#define SPEAKER_TASK_CORE   1
#define SPEAKER_VOLUME      70        // the codec's output volume until one is saved, 0..100
#define SPEAKER_PATHS_MAX   (SRV_CHANNELS_MAX * 2 * SRV_NAME_MAX)   // the saved channels, '\n'-joined paths

esp_err_t speaker_start(void);        // the codec, I2S and the task; on an error there is no speaker
bool speaker_ready(void);
void speaker_play(bool on);           // some channel is monitored, or none is; off to on starts afresh
int  speaker_volume(void);
void speaker_set_volume(int volume);  // 0..100, at once
// The card's state in NVS: the monitored channels by path (so a channel list
// changed since is matched by name, and a removed channel is dropped) and the
// volume. speaker_restore applies what was saved, after the core and the
// speaker have started; it takes the core's lock.
void speaker_paths(srv_t *s, char *buf, size_t cap);   // the monitored channels; call with the core's lock held
void speaker_save(const char *paths, bool broadcast);  // and the volume; writes flash, so not under the lock
void speaker_restore(srv_t *s);
// One Opus frame from the monitored channel. Called under the core's lock (one
// caller at a time); never blocks: a frame that finds the queue full is dropped.
void speaker_voice(uint32_t session, int64_t sequence, const uint8_t *opus, size_t len, bool last);
