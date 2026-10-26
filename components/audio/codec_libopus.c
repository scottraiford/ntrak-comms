// libopus behind audio_codec_ops_t. State is placed with the caller's
// allocator (opus_*_get_size + _init), so on the device it can be pinned to
// internal RAM instead of landing in PSRAM like any large malloc would.
#include "audio_codec.h"
#include "opus.h"
#include <stdlib.h>

static void *enc_create(int rate, int bitrate, int complexity, void *(*alloc)(size_t))
{
    OpusEncoder *e = alloc((size_t)opus_encoder_get_size(1));
    if (!e || opus_encoder_init(e, rate, 1, OPUS_APPLICATION_VOIP) != OPUS_OK) { free(e); return NULL; }
    opus_encoder_ctl(e, OPUS_SET_BITRATE(bitrate));
    opus_encoder_ctl(e, OPUS_SET_COMPLEXITY(complexity));
    opus_encoder_ctl(e, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    // No in-band FEC: it costs ~22% of the encoder and nothing decodes it (our decoders never
    // ask for the redundant frame, and loss on a LAN is rare). PLC covers a lost packet.
    opus_encoder_ctl(e, OPUS_SET_INBAND_FEC(0));
    opus_encoder_ctl(e, OPUS_SET_PACKET_LOSS_PERC(0));
    return e;
}
static int  enc_encode(void *e, const int16_t *pcm, int n, uint8_t *out, int cap) { return opus_encode(e, pcm, n, out, cap); }
static void enc_set_bitrate(void *e, int bitrate) { opus_encoder_ctl((OpusEncoder *)e, OPUS_SET_BITRATE(bitrate)); }
static void enc_destroy(void *e) { free(e); }

static void *dec_create(int rate, void *(*alloc)(size_t))
{
    OpusDecoder *d = alloc((size_t)opus_decoder_get_size(1));
    if (!d || opus_decoder_init(d, rate, 1) != OPUS_OK) { free(d); return NULL; }
    return d;
}
static void dec_reset(void *d) { opus_decoder_ctl((OpusDecoder *)d, OPUS_RESET_STATE); }
static int  dec_nb_samples(void *d, const uint8_t *data, int len) { return opus_decoder_get_nb_samples(d, data, len); }
static int  dec_decode(void *d, const uint8_t *data, int len, int16_t *pcm, int max) { return opus_decode(d, data, len, pcm, max, 0); }
static void dec_destroy(void *d) { free(d); }

const audio_codec_ops_t audio_codec_libopus = {
    .enc_create = enc_create, .enc_encode = enc_encode, .enc_set_bitrate = enc_set_bitrate, .enc_destroy = enc_destroy,
    .dec_create = dec_create, .dec_reset = dec_reset, .dec_nb_samples = dec_nb_samples,
    .dec_decode = dec_decode, .dec_destroy = dec_destroy,
};
