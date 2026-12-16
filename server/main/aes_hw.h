#pragma once
// Voice encryption on the chip's AES engine. The server seals every relayed
// packet once per listener (OCB2, ~9 AES blocks for a station's frame); in C
// that is most of the voice task's time. aes_hw_start checks the engine
// against the C on known blocks, times both, and switches only if they agree.
#include <stdbool.h>
bool aes_hw_start(void);
