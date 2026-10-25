# Mumble client plan

Nothing here is written yet. This is the plan the scaffold was built for.

## Why Mumble fits

The server does not transcode - it forwards Opus payloads verbatim. That means peers on desktop
Mumble will send **48 kHz fullband**, but the decoder can be created at a lower rate and libopus
resamples internally, so the decode side is cheap. Encoding at a lower rate is equally fine; the
other end just hears narrower audio.

## The server

Probed 2026-10-25 from the development network. **umurmur 0.2.20**, protocol **1.2.4**, Linux
on MIPS (a router), port 64738. TLS 1.3 negotiates. `CodecVersion.opus = true`. Welcome text
"Orlando N-Trak voice chat"; `ServerConfig.message_length = 512`. Channel tree: Root (0) → `Lobby`
(1) → `Red team` (2), `Blue team` (3). Self-signed certificate, SHA-256
`d4c1785d558e0571a37d5784c18a40a79d749d9b8cb1b0a2db88c2cf2fd65779`.

Two things the capture taught that the spec does not say:

- **`ChannelState` and `UserState` are partial updates.** Channel 1's second `ChannelState`
  carried no `name`. Merge by id; never replace.
- **The client's own `UserState` arrives before `ServerSync`**, i.e. before the client knows
  its session id. Resolve "which user is me" after `ServerSync`, not as `UserState`s arrive.

**Compatibility strategy: announce 1.2.4, speak legacy.** umurmur is 1.2.x; Mumble servers up
to 1.5 accept a 1.2.x client and, for one, use the legacy voice packet format and OCB2 rather
than the protobuf UDP format 1.5 introduced. One code path covers both ends. `Authenticate`
sets `opus = true` and no CELT versions; if a server ever answers `CodecVersion.opus = false`
the station cannot talk and says so. Server passwords are supported in `Authenticate`; client
certificates are not.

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

## What exists

`components/mumble/` (2026-10-25): TLS control channel with hand-rolled protobuf, the legacy
voice framing over the TCP tunnel, a merged channel/user model, join with confirmation, cert
pinning, ping and liveness. Verified three ways, all without hardware:

- `make host-test` - unit tests. `test_client.c` drives the state machine through a scripted
  in-memory transport: handshake in the real server's order, partial-update merging, self
  resolution after `ServerSync`, join confirmation, voice both ways, an oversized message
  skipped, a frame split across reads, the ping timer, liveness, `Reject`, pinning.
- `make host-cli` - `build-host/mumble_cli`, the same client on OpenSSL.
- `make host-itest` - two CLI instances in one channel on the real server; one sends 25 fake
  voice packets, the other counts what the server relays. **The server forwards Opus payloads
  verbatim, so a recognisable fake payload proves the framing end to end with no codec.** It
  creates two transient users (`ntrak-listen`, `ntrak-send`) for about eight seconds.

**Protobuf is hand-rolled** (`pb.c`, ~130 lines): the message subset uses only varint, bool,
string and bytes, and a generic wire-format reader with per-message field switches covers it.
nanopb would add a Python generator to every build, including the host one, for no gain here.
Unknown fields are skipped, so new server versions adding fields cost nothing.

Not built: UDP with OCB2 (the `CryptSetup` key and nonces are kept for it), `VoiceTarget`,
text messages out, positional audio.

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

## Four buttons: join on first press, then transmit

Decided 2026-10-25 (`docs/ui.md` §4). A station **hears only the channel it has joined**, and
pressing a button whose channel is not joined **joins it**; pressing the joined button (or
holding through the join) **transmits**. Join is the primitive, deliberately.

`VoiceTarget` was considered and rejected: it lets a client transmit to channels it is not in,
which is exactly wrong here - the station must hear the channel it speaks to, and "hear only the
joined channel" makes a join the correct operation. Channel listeners were likewise not needed.
The join costs a round trip once per channel change, and the UI's grown button means the user
usually reuses the last channel, so that cost is paid rarely.

**The join gates the transmit.** The station is not in the new channel until the server's
`UserState` confirms it; audio sent before then lands in the *previous* channel. Transmission
starts at the later of the UI's grow animation completing and the confirmation arriving.

```
on ServerSync:        resolve 4 channel names -> ids from ChannelState
on press N (not joined):
                      send UserState{ session: own, channel_id: id[N] }
                      state: JOINING(N); mic stays closed
on UserState(own, channel_id == id[N]):
                      state: JOINED(N); if finger still down and animation
                      complete -> mic open, packets flow
on PermissionDenied:  state unchanged; event to ui (button shrinks, error)
on press N (joined):  mic open while held
on release:           mic closed; send the terminator-bit frame
```

A button whose channel does not exist on the server is shown disabled, not hidden.

## Open questions

- Opus on the device: Espressif's `esp_audio_codec` (binary, optimised for the S3's vector
  unit) versus vendored libopus (open, host-testable, slower). Leaning `esp_audio_codec` - the
  CPU budget is the constraint - with the pure-logic parts of `audio` host-tested regardless.
- The device transport: esp-tls behind `mumble_transport_t`, in `station`, with the read
  timeout mapped onto `esp_tls_conn_read` + `select`.
- Whether M5Unified (via arduino-esp32 as a managed component) is the right way to get CoreS3
  board bring-up, or whether hand-written AXP2101/AW9523B init is less total weight. M5Unified's
  source is the reference either way.
- Grow-animation duration versus typical join latency on the target server - the animation
  should normally outlast the round trip so the gate is invisible.
