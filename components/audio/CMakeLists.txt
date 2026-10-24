# Hard real-time: 20 ms I2S deadline, pinned to core 1. Must not depend on
# `mumble` or `ui` - it reaches the network only through the ring buffers.
idf_component_register(
    SRCS "audio.c"
    INCLUDE_DIRS "include"
    REQUIRES contracts bsp driver
)
