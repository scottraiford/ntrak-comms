#pragma once
// The codec behind the pipeline, as a vtable: libopus on the host (and on
// the device if that is what gets linked), so the pipeline's tests exercise
// a real encoder and decoder. Decoders must conceal (data == NULL) so lost
// packets are filled rather than skipped.
#include <stddef.h>
#include <stdint.h>

typedef struct {
    void *(*enc_create)(int sample_rate, int bitrate, int complexity, void *(*alloc)(size_t));
    int   (*enc_encode)(void *enc, const int16_t *pcm, int frame_samples, uint8_t *out, int cap);  // bytes, <0 error
    void  (*enc_set_bitrate)(void *enc, int bitrate);                                           // between frames
    void  (*enc_destroy)(void *enc);
    void *(*dec_create)(int sample_rate, void *(*alloc)(size_t));
    void  (*dec_reset)(void *dec);                                                            // new talker in this slot
    int   (*dec_nb_samples)(void *dec, const uint8_t *data, int len);                          // samples in a packet
    int   (*dec_decode)(void *dec, const uint8_t *data, int len, int16_t *pcm, int max_samples);   // samples; data NULL = conceal max_samples
    void  (*dec_destroy)(void *dec);
} audio_codec_ops_t;
