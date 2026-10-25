# Hard real-time: 20 ms I2S deadline, pinned to core 1. Must not depend on
# `mumble` or `ui` - it reaches the network only through the ring buffers.
# audio_pipeline.c and codec_libopus.c are platform-free and host-tested
# against the same vendored libopus (components/opus).
idf_component_register(
    SRCS "audio.c" "audio_pipeline.c" "codec_libopus.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES contracts bsp
    PRIV_REQUIRES opus esp_driver_i2s esp_timer esp_ringbuf
)
