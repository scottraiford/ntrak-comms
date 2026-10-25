#pragma once

// Data-plane types. Shared by `audio` and `mumble`, which never include each
// other's headers - they meet here and in the ring buffers `station` hands
// them at init. See docs/architecture.md, "Control plane and data plane".

#include <stdint.h>

#define AUDIO_FRAME_MS        20
#define AUDIO_SAMPLE_RATE_HZ  24000
#define AUDIO_SAMPLES_PER_FRAME (AUDIO_SAMPLE_RATE_HZ / 1000 * AUDIO_FRAME_MS)

// Generous ceiling for one Opus frame at ~32 kbps; frames are far smaller.
#define AUDIO_MAX_ENCODED_BYTES 256

// Ring buffers carry *encoded* packets, never PCM.
typedef struct {
    uint32_t session;                          // Mumble session id; 0 = local capture
    uint16_t sequence;                         // 10 ms units; a 20 ms frame advances it by 2
    uint16_t len;
    uint8_t  last;                             // end of a transmission
    uint8_t  data[AUDIO_MAX_ENCODED_BYTES];
} audio_packet_t;
