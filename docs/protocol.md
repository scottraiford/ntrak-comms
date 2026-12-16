# Mumble client and resource budget

The plan the scaffold was built for, and what was built against it (sections dated 2026-10-25).

## Why Mumble fits

The server does not transcode - it forwards Opus payloads verbatim. That means peers on desktop
Mumble will send **48 kHz fullband**, but the decoder can be created at a lower rate and libopus
resamples internally, so the decode side is cheap. Encoding at a lower rate is equally fine; the
other end just hears narrower audio.

## The server

**The test server, probed 2026-10-25: `192.168.8.1:64738`**, umurmur 0.2.20, protocol 1.2.4,
`CodecVersion.opus = true`, `max_bandwidth = 96000`, welcome "Welcome to Orlando N-Trak!".
Channel tree: Root (0) → `Lobby` (1) → `Red` (2), `Blue` (3), `Green` (4), `Purple` (5).
Self-signed certificate (C=US, ST=Florida, L=Orlando), SHA-256
`365b3703f08838c5b2c24d350634a9af1a42c335ccd9e8a0fea6baae1110ced5`, valid to 2027-10-25. It is the
default for `make host-itest` / `host-voice` (`MUMBLE_SERVER`) and in `stations.example.csv`.

The earlier development server (`192.168.26.1`, the same umurmur build on a MIPS router,
channels `Lobby` → `Red team`, `Blue team`, fingerprint `d4c1785d…2fd65779`) is where the
notes below were first taken, and where the bandwidth clamp was exercised with its limit
lowered to 20,000.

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
certificates are not. **Access tokens** (`Authenticate.tokens`, field 3, one per code) go with the
first `Authenticate`; a change while connected goes out at once as a second `Authenticate`
carrying only the tokens, which Mumble servers take as the client's whole list - an empty one
clears it. A change made while still signing in follows `ServerSync`.

## Resource budget

**Measured 2026-10-25** on the real build. IDF reports **341,760 bytes of DIRAM** for this
configuration (the rest of the 512 KB is cache and ROM-reserved). With **everything linked** -
WiFi, lwIP, esp-tls/mbedTLS, NVS, LVGL 9.6, the Mumble client with UDP, the station, libopus,
and `bsp` with the esp_lcd panel, touch, SPI, I2C and I2S drivers, plus the OTA page server -
the firmware uses **122 KB of it statically, leaving 220 KB** for every heap allocation and
task stack. (The bare scaffold used 57 KB; WiFi, mbedTLS and LVGL's statics were 65 KB; the
display and bus drivers 13 KB. An earlier figure of 135 KB was measured against a stale
`sdkconfig` that lacked later defaults; regenerating it is what gave the 13 KB back.) The app image is 1.64 MB, 48% of a 3 MB OTA slot free.
`sizeof(mumble_client_t)` on the Xtensa target is **12,608 bytes** and lands in PSRAM.

What the running firmware will put in that 220 KB, with measured figures where they exist:

| | Internal RAM |
|---|---|
| Task stacks: audio **32 (measured scratch + margin)**, station 12, ui 10, main 4, IDF's own ~20 | ~78 KB |
| WiFi static rx/tx buffers (DMA, allocated at init) | ~16 KB |
| Opus encoder + 3-decoder pool (**measured**, fixed-point) | 68.8 KB |
| Audio frame buffers + decode scratch (internal) | ~10 KB |
| I2S DMA buffers | ~20 KB |
| LVGL draw buffers, 2 x 5 lines RGB565 (render overlaps the SPI send; single-buffered measured ~35 ms per full repaint, the bus floor is 30.7 ms) | ~6.5 KB |
| Event loops, logging, slack | ~10 KB |
| **Total** | **~209 KB against 220 KB** |

Everything that is not real-time is already in PSRAM: the TLS session (`MBEDTLS_EXTERNAL_MEM_ALLOC`),
WiFi/lwIP's eligible buffers, the Mumble client (12.6 KB), the core and bridge, the snapshot,
the queues and both voice rings, the three jitter FIFOs, and LVGL's 48 KB pool (**measured peak
~32.5 KB** over every screen). The projection leaves **~14 KB** of margin; the root pane's
Memory line and the heap log line after boot replace this table the day hardware runs. The
levers if hardware disagrees, in order:

1. **The audio task stack is sized from a measurement**, not an estimate. libopus's scratch at
   this configuration peaks at **23.5 KB** (host canary measurement, 2026-10-25, an upper bound
   for the device's 32-bit pointers); with `VAR_ARRAYS` that scratch is on the task stack, so
   32 KB carries ~8 KB of margin. The bench confirms it with `uxTaskGetStackHighWaterMark`.
2. A decoder pool of 2 (-18 KB): two remote talkers at once instead of three. Sidetone is the
   raw mic mixed into the output while the mic gate is open and never touches a decoder, so it
   is unaffected.
3. libopus's pseudostack (`NONTHREADSAFE_PSEUDOSTACK`) with the scratch buffer in **PSRAM**:
   the task stack drops to ~16 KB and the 23.5 KB of scratch leaves internal RAM entirely,
   -32 KB, at a CPU cost that only hardware can measure (the S3's 32 KB data cache would hold
   most of the working set). With the buffer internal instead it saves only ~4 KB. Either
   way build it with `ENABLE_HARDENING`: **the plain pseudostack has no bounds check** and an
   overflow silently corrupts the heap; hardened, `PUSH` calls `CELT_FATAL("pseudostack
   overflow")`, which is how the 23.5 KB figure was bracketed. Only the audio task may call
   libopus under this option - already true of the design.
4. The data cache can be shrunk from 64 KB to 32 KB for +32 KB of DIRAM, but that slows every
   PSRAM access, and the design leans on PSRAM - measure before pulling that one.

An update-mode boot (`docs/architecture.md`, "OTA") starts neither audio nor the client, so the
update page's ~10 KB runs in the space those would have taken.

**Keep Opus state and I2S DMA buffers in internal SRAM** - PSRAM latency in the codec hot loop
costs more than the RAM is worth. Core 0 carries WiFi and TLS; core 1 carries I2S, the codec
and the audio pipeline.

Two traps that are cheap to avoid and expensive to debug:

- **Opus stack.** libopus with `VAR_ARRAYS` wants its scratch (23.5 KB measured here) on the
  *stack* inside the encode call. The audio task has 32 KB; or build with the pseudostack.
- **WiFi modem sleep must be off** (`esp_wifi_set_ps(WIFI_PS_NONE)` in the glue). Power save
  adds 100 ms+ of jitter and ruins the experience.

On the device, `components/station/station_transport_esp.c` is the transport: esp-tls with no CA
(`CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY`), the peer certificate's SHA-256 taken from mbedTLS for
the client to pin, a non-blocking socket with `select()` for the read timeout. The Mumble client
itself is allocated with plain `calloc` and, at 12.6 KB, lands in PSRAM under the project's
`SPIRAM_MALLOC_ALWAYSINTERNAL=4096` policy.

**UDP voice with OCB2-AES128** (2026-10-25): `aes128.c` is a plain-C single-block AES, `crypt.c` a
reimplementation of Mumble's `CryptState` - OCB2, one nonce byte and a three-byte tag per
datagram, the late/lost/replay nonce rules, and the 2019 XEX* mitigation on both sides. On
`CryptSetup` the client opens the datagram transport and pings; the first datagram the server
answers marks the path up and voice moves off the tunnel. Ten seconds of silence moves it back;
eight consecutive decrypt failures request a nonce resync over TCP. `make host-itest` now asserts
that all 25 packets arrived **over UDP**, which proves the cipher interoperates with the server in
both directions. `test_crypt.c` carries the FIPS-197 vector, round trips at every length class,
tag failures, replay, loss, lateness, the nonce wrap, and the mitigation's bit flip.

**End to end** (`make host-voice`): two host stations - core, bridge, this client over TLS and
UDP, the audio pipeline with the vendored libopus - join a channel through their buttons on the
real server; the talker's two seconds of tone arrive at the listener as 101 audible decoded
frames. The one bug it found before running: the pipeline's terminator packet is emitted after
the mic is muted, and the bridge's gate had to learn to let that one packet through.

Still not built: `VoiceTarget` (not needed under the join model), text messages out, positional
audio.

## The client (`components/mumble`)

No complete public ESP32 Mumble voice client appeared to exist - the projects that turn up stop
at the control channel - so this one is written from scratch, host-buildable, with no ESP-IDF
header:

1. **TLS/TCP control channel.** A hand-rolled protobuf codec (`components/mumble_wire/pb.c`, shared with the server; the dozen message types
   the client needs, no generator): `Version`, `Authenticate`, `CryptSetup`, `ServerSync`,
   `ChannelState`/`ChannelRemove`, `UserState`/`UserRemove`, `PermissionDenied`, `Reject`,
   `Ping`, `UDPTunnel`. Servers almost universally use self-signed certificates, so the client
   pins the SHA-256 fingerprint its transport reports rather than verifying a chain. mbedTLS's
   inbound content length stays at 16 KB - a busy server's initial sync emits large records.
2. **Voice packet framing.** Header byte (`type<<5 | target`), Mumble varints (`mvarint.c`) for
   session and sequence, payload length with the terminator bit, Opus payload up to
   `MUMBLE_VOICE_MAX` (1000 bytes); positional audio ignored.
3. **UDP crypto.** OCB2-AES128 in plain C (below); voice rides UDP when the server answers
   there and the TLS tunnel (`UDPTunnel`) otherwise, switching automatically.

## CPU budget (2026-10-26)

Estimated, not measured on the device: the vendored libopus timed on a Mac at each setting,
scaled by a published ESP32-S3 measurement of the same library (fixed-point, 240 MHz, 16 kHz
VOIP complexity 5 speech: 9.8 ms per 20 ms frame - the esphome/micro-opus encode benchmark).
Expect +-30%; the S3's 16 KB instruction cache is shared with core 0's WiFi and LVGL code, which
the benchmark did not have to contend with.

| Core 1, per 20 ms frame | 160 MHz | **240 MHz** |
|---|---|---|
| Encode, 24 kHz hybrid, complexity 5, in-band FEC (the first configuration) | ~23 ms | ~15 ms |
| Encode, complexity 5, no FEC | ~18 ms | ~12 ms |
| **Encode, complexity 2, no FEC (now)** | ~13 ms | **~9 ms** |
| Encode, complexity 0 | ~7 ms | ~5 ms |
| Decode, one station's stream / one desktop client's 48 kHz stream | 3.4 / 4.5 ms | 2.2 / 3.0 ms |
| Mixing, copies, rings, I2S | ~0.5 ms | ~0.3 ms |
| Echo canceller, while the far end is heard ("Echo") | ~2 ms | ~1.3 ms |
| Mic gate, while transmitting | <0.05 ms | <0.03 ms |

The first configuration overran the frame whenever the station transmitted, at the S3's
default 160 MHz. Three changes fixed it: **240 MHz** (`sdkconfig.defaults`), **no in-band FEC**
(it cost ~22% of the encoder and nothing decodes it - our decoders never request the redundant
frame, and PLC covers a lost packet on a LAN), and **complexity 2** (`AUDIO_COMPLEXITY`; 5 cost
~1.4x for little audible gain on speech). Now: ~12 ms transmitting with one remote talker, ~18
ms in the rare worst case of transmitting over three desktop talkers. If hardware disagrees,
complexity 0 halves the encoder again. An overrun no longer buzzes: the playback channel has
`auto_clear_after_cb`, so a starved DMA buffer plays silence instead of its old contents.

## Latency

| Stage | |
|---|---|
| Capturing one frame | 20 ms |
| Encoding (240 MHz, complexity 2) | ~9 ms |
| Opus lookahead | 6.5 ms |
| Waiting for the station task | ~0: audio signals an eventfd that the network wait selects on |
| LAN, through the server | 2-10 ms |
| Received datagram to the receive ring | ~0: the UDP socket is in the same select |
| Waiting for the next audio frame | avg 10 ms |
| Jitter prefill | **40 ms** (was 60) |
| Decoding | ~2 ms |
| Playback DMA ring (4 x 20 ms, kept full) | ~60 ms |
| **Mouth to ear** | **~150-160 ms** (was ~190-210) |

The station task used to block up to 20 ms in the TLS socket's `select`, so a captured packet
waited for that timeout and a UDP datagram waited for it too. Now `station_transport_esp_watch`
adds the UDP socket and an eventfd to that `select`; the audio task calls `contracts->tx_wake`
after queueing a packet, and the wait returns at once. The jitter buffer holds *encoded* packets
(40 ms prefill, 200 ms depth, up to 120 ms of concealment). The next lever is the playback DMA
ring: 3 descriptors instead of 4 is -20 ms, at the cost of 20 ms less tolerance for a stall
(a flash erase stalls both cores' caches for tens of milliseconds).

## Echo

Two stations latched on in one channel echoed (bench, 2026-10-26): each earpiece leaks into its
own mic - acoustically, most in a handset, and through the TRRS plug's shared ground - and the
station sends it back. Three measures, in the order the mic meets them:

- **The ES8388's ALC boosts at most +11.5 dB** (ADCCONTROL10 MAXGAIN 011, was +23.5 dB). In pauses
  it pulled the leaked far end up towards its target level.
- **An echo canceller** (`audio_aec.c`, in `audio_pipeline_condition` after the high-pass). The
  leak is short and its delay fixed, so this is not a room canceller:
  - *The delay* - the playback and capture DMA, ~60 ms, constant because both run on one I2S
    clock - is found from the far end's speech: the onsets of its envelope (1 ms bins, high-passed
    as the mic is) are cross-correlated with the mic's over 22-250 ms. A lag is believed at a
    normalised correlation of 0.25 held for 10 frames (an echo measures 0.5-0.9, chance under
    0.1), after ~1-2 s of far-end speech. Nothing is played to measure it, and a slip in the DMA
    is found again the same way, in ~5 s.
  - *The path* - 128 taps, 5.3 ms, from 1.3 ms before that delay - is learned by NLMS from what
    was played, sidetone included, high-passed like the mic. Sidetone is then made from the
    cleaned mic, so it carries the local talker and not the far end.
  - *Double talk* must not unteach it. A bin (1 ms) is the local talker when the mic is 6 dB
    over the echo the reference explains - over 5 ms, so voicing does not trip it, or 12 dB in
    the bin itself, for onsets - with the path's gain tracked from below so the far end's pauses
    keep it honest. Elsewhere the step follows the residual echo's share of the error: the
    share the filter has been leaving where the far end spoke alone, tracked from below and
    rising 20 dB a second when not met, so a talker too quiet to detect still slows it.
  - *Never worse than the mic*: if the filter's output has more energy than the mic where the
    far end spoke alone (judged over ~100 ms), the mic is passed through, crossfaded.
  - Cost: two passes of 128 multiply-adds per sample while the far end is heard, fused into one
    loop - ~1.3 ms per frame on the S3, estimated, not measured; nothing while it is silent.
    Memory: ~4 KB internal (taps, the frame's window), 19 KB PSRAM (the played history, the delay
    search). *Echo canceller* (Audio configuration) turns it off; on again starts it afresh.
  - `test_aec` runs it against a simulated handset (synthetic speech, a 3 ms path behind 60 ms,
    a -70 dBFS floor): 43 dB removed within 3 s, 44 dB with the far end alone, 33 dB through
    double talk with the local talker only 4 dB over the echo (it stays 34 dB clean), 41 dB just
    after; 44 dB after a 20 ms slip, 46 dB after the path inverts and grows 5 dB; with no echo,
    or no far end, the mic is left alone. `test_pipeline` loops a station's earpiece into its own
    mic through the whole pipeline: 30 dB more removed than with it off.
- **Ducking** (`audio_pipeline_capture`), behind the canceller for what it leaves: while far-end
  audio has played in the last 200 ms, the transmitted mic is cut by 24 dB, unless it is louder
  than that far-end audio, which is the local talker. The far end's level is a peak decaying 1 dB
  per frame. Sidetone is not ducked. Cost: two passes over the frame. Talking over each other
  partly cuts the quieter one out, which suits push-to-talk. `test_pipeline` checks echo leaves
  15+ dB quieter and a local talker goes through.

## The server's bandwidth limit

`ServerSync.max_bandwidth` is the most a client may send in bits per second **including packet
overhead**, and the reference server drops packets from clients that exceed it. The overhead
per voice packet is IP 20 + UDP 8 + OCB2 4 + type 1 + sequence 2 + length 2 = 37 bytes, or 49
when voice rides the TCP tunnel; at 50 packets/s (20 ms frames) that is 14.8 or 19.6 kbps.
`station_core` owns the decision: on every sync and every save it sets the encoder to
`min(configured, max_bandwidth - 19,600)`, floored at 6 kbps, using the tunnel figure so a
fallback to TCP never pushes the station over. The configured value is kept; the Audio pane
shows both when they differ.

A consequence of 20 ms frames: no stream fits under about **26 kbps** of limit, and a limit of
20,000 (as the development server was set to on 2026-10-25) is below the floor. umurmur
advertised it and relayed the 6 kbps stream regardless; the reference server would not. **At 6 kbps
the Mac station was confirmed intelligible by ear** (2026-10-25) - Opus drops to narrowband SILK at
that rate, and speech survives it. The
way to honour lower limits is longer packets - 40 ms halves the overhead - which is a pipeline
and I2S frame-size change, not a clamp change.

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

Bindings are **channel paths** (`mumble_channel_path`, `mumble_find_channel_path`): names joined
by `/` from the root down, `/` for the root itself. Exact path first, then a bare name anywhere
in the tree. The bridge pushes the server's full list (as paths, up to 16) into the snapshot at
sync and on every live `ChannelState`/`ChannelRemove`, and availability is re-resolved then.

## Open questions

- ~~Opus on the device~~ **Decided 2026-10-25: libopus 1.6.1 from source** (`components/opus`, a
  shallow git submodule), fixed-point, no float API, no DNN features, compiled at -O2. From source
  rather than Espressif's binary `esp_audio_codec` so codec state is placed with
  `opus_*_get_size` + `_init` into internal RAM, and so `make host-test` runs the pipeline against
  exactly the code the device runs. Measured state, fixed-point: **encoder 15,268 B, decoder
  18,404 B** - a pool of 3 decoders plus the encoder is **68.8 KB**, against the 79 KB
  estimated. The binary library stays the fallback if CPU measurement on hardware says the S3
  cannot keep up with fixed-point libopus at 24 kHz, complexity 2 ("CPU budget" above).
- ~~The device transport~~ Built: esp-tls behind `mumble_transport_t`
  (`station_transport_esp.c`), lwIP UDP behind `mumble_udp_t` (`station_udp_esp.c`).
- ~~M5Unified for board bring-up~~ Decided: a hand-written transcription of M5Unified, M5GFX and
  M5Module-Audio in `components/bsp` (`docs/hardware.md`), so the firmware carries no Arduino
  layer. Never run; the bench judges it first.
- Grow-animation duration versus typical join latency on the target server - the animation
  should normally outlast the round trip so the gate is invisible.
