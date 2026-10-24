# Mumble client plan

Nothing here is written yet. This is the plan the scaffold was built for.

## Why Mumble fits

The server does not transcode - it forwards Opus payloads verbatim. That means peers on desktop
Mumble will send **48 kHz fullband**, but the decoder can be created at a lower rate and libopus
resamples internally, so the decode side is cheap. Encoding at a lower rate is equally fine; the
other end just hears narrower audio.

## Resource budget

ESP32-S3 at 240 MHz, per core. No AEC (close-coupled transducers), no Bluetooth.

| | CPU | RAM |
|---|---|---|
| Opus encode, 24 kHz SWB, ~32 kbps, complexity 5-8 | ~20-30% | ~25 KB state + 48 KB task stack |
| Opus decode, **pool of 3** (output 24 kHz) | ~5-10% each | ~54 KB |
| TLS + control channel | bursty | ~40 KB |
| WiFi / lwIP | - | ~50 KB |
| I2S + jitter buffers | ~5% | ~20 KB |

**Revised:** this table originally assumed a single decoder. Mumble servers do not mix - each
talker arrives as a separate stream with its own stateful Opus decoder - so a pool is required
and codec state is ~79 KB rather than ~45 KB. See "Multi-speaker mixing" in
`docs/architecture.md`.

Roughly 230 KB against ~320 KB of usable internal DRAM, with core 1 about half busy. The 8 MB
PSRAM is headroom, not a requirement - but **keep Opus state and I2S DMA buffers in internal
SRAM**; PSRAM latency in the codec hot loop costs more than the RAM is worth.

Two traps that are cheap to avoid and expensive to debug:

- **Opus stack.** libopus with `VAR_ARRAYS` wants 15-25 KB of *stack* inside the encode call.
  Give the audio task 48 KB or build with the pseudostack.
- **WiFi modem sleep must be off.** Power save adds 100 ms+ of jitter and ruins the experience.

Core 0 carries WiFi and TLS; core 1 carries I2S, the codec and the audio pipeline.

## Protocol work

No complete public ESP32 Mumble voice client appears to exist - the projects that turn up stop at
the control channel. Expect to write:

1. **TLS/TCP control channel.** Protobuf (nanopb): `Version`, `Authenticate`, `CryptSetup`,
   `ServerSync`, `ChannelState`, `UserState`, `Ping`. Servers almost universally use self-signed
   certs, so pin the fingerprint rather than verifying a chain. Keep mbedTLS's inbound content
   length at 16 KB - a busy server's initial channel/user sync emits large records, and
   max-fragment-length negotiation is not reliable against the Qt/OpenSSL server.
2. **Voice packet framing.** Header byte (`type<<5 | target`), varints for session and sequence,
   payload length with the terminator bit, Opus payload, optional 3x float positional audio.
   Needs a small varint codec.
3. **UDP crypto.** OCB2-AES128 over the hardware AES-ECB block ops; Mumble's `CryptState` is
   short and portable. OCB2 is cryptographically weak and upstream carries a mitigation; a
   GCM-based mode has been discussed for years and some third-party servers advertise one -
   **verify what the target server actually speaks** before assuming anything but OCB2.

**Ship v1 over TCP.** Tunnel voice inside the TLS connection (`UDPTunnel`, message type 1) and
skip step 3 entirely. The cost is head-of-line blocking under loss; the benefit is a working
client with no crypto code. Add UDP later.

Expect ~80-150 ms mouth-to-ear on the LAN with 20 ms frames and a 60-120 ms adaptive jitter
buffer holding *encoded* packets (a few hundred bytes each), not PCM.

## Channel cycling

The button on Port B (G9) advances through a **configured, ordered list of channel names held in
NVS** - not through whatever arrives. `ChannelState` messages show up in no guaranteed order, and
a fixed list is what makes all six stations agree on what "next" means.

```
build name -> channel_id map from ChannelState
on press: idx = (idx+1) % list_len
          send UserState{ session: own_session, channel_id: map[list[idx]] }
server confirms with UserState, or PermissionDenied -> error tone, skip
```

Feedback: CoreS3 has a 320x240 touchscreen, so show the channel name - better than counting
beeps. A short name clip into the earpiece is still worth it for users not looking at the unit
(16 kHz ADPCM is ~8 KB per name against 16 MB of flash). Long-press for mute or
return-to-default.

Debounce ~40 ms in software plus 100 nF across the switch.

## Open questions

- Which ESP-IDF component provides libopus, versus vendoring it.
- Whether M5Unified (via arduino-esp32 as a managed component) is the right way to get CoreS3
  board bring-up, or whether hand-written AXP2101/AW9523B init is less total weight. M5Unified's
  source is the reference either way.
- Whether to run voice-activity detection or require a button press to transmit.
