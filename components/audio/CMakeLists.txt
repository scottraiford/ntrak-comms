# Hard real-time: 20 ms I2S deadline, pinned to core 1. Must not depend on
# `mumble` or `ui` - it reaches the network only through the ring buffers.
# audio_pipeline.c, audio_aec.c, audio_gate.c and codec_libopus.c are platform-free and
# host-tested, the codec against the same vendored libopus (components/opus).
idf_component_register(
    SRCS "audio.c" "audio_pipeline.c" "audio_aec.c" "audio_gate.c" "codec_libopus.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES contracts bsp
    PRIV_REQUIRES opus esp_driver_i2s esp_timer esp_ringbuf
)
# The echo canceller's filter is ~250 float multiply-adds per sample: -O2 regardless of the
# project's -Og, as libopus is.
set_source_files_properties(audio_aec.c PROPERTIES COMPILE_OPTIONS "-O2")
