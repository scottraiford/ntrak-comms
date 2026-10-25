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

## Four channels: voice targets and listeners

Superseded on 2026-10-25: the original design cycled through channels with a physical button.
The UI spec (`docs/ui.md`) replaces that with four PTT squares, each bound to a Mumble channel,
and that changes the protocol work rather than just the UI.

A client is in **one** channel and transmits to it, so "press square N" must not mean "join
channel N" - that is a `UserState` round trip per press and the station only ever hears the
channel it last spoke to. Mumble's primitive for this is **`VoiceTarget`**: register up to 30
targets, each naming channels (and optionally users), and tag each voice packet with a 5-bit
target id in the header byte (`type<<5 | target`). Register four targets at connect, one per
square; transmit with target N on press. No join, no latency, no state change.

To **hear** all four channels, use **channel listeners** (`UserState.listening_channel_add`,
Mumble ≥ 1.4): sit in a home channel, listen to the other three. Needs a 1.4+ server - verify
against the actual one before building on it. Fallback: hear only the home channel.

The four `{label, channel name, color}` bindings live in NVS (`docs/ui.md` §6); `ChannelState`
messages resolve names to ids after `ServerSync`. A square whose channel does not exist on the
server is shown disabled, not hidden.

```
on ServerSync:   resolve 4 channel names -> ids from ChannelState
                 send VoiceTarget{id: 1..4, targets: [{channel_id}]}
                 send UserState{listening_channel_add: [the other three]}
on press N:      transmit with header target = N while held
on PermissionDenied / missing channel: square N disabled, error shown
```

## Open questions

- Which ESP-IDF component provides libopus, versus vendoring it.
- Whether M5Unified (via arduino-esp32 as a managed component) is the right way to get CoreS3
  board bring-up, or whether hand-written AXP2101/AW9523B init is less total weight. M5Unified's
  source is the reference either way.
- Press-and-hold versus latch on the PTT squares (`docs/ui.md` §7). VAD is off the table:
  the squares are the transmit trigger.
