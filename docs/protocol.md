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

**Measured 2026-10-25** on the real build. IDF reports **341,760 bytes of DIRAM** for this
configuration (the rest of the 512 KB is cache and ROM-reserved). With **everything linked** -
WiFi, lwIP, esp-tls/mbedTLS, NVS, LVGL 9.6, the Mumble client with UDP, the station, libopus,
and `bsp` with the esp_lcd panel, touch, SPI, I2C and I2S drivers, plus the OTA page server -
the firmware uses **122 KB of it statically, leaving 220 KB** for every heap allocation and
task stack. (The bare scaffold used 57 KB; WiFi, mbedTLS and LVGL's statics were 65 KB; the
display and bus drivers 13 KB. An earlier figure of 135 KB was measured against a stale
`sdkconfig` that lacked later defaults; regenerating it is what gave the 13 KB back.) The signed app image is 1.64 MB, 48% of a 3 MB OTA slot free.
`sizeof(mumble_client_t)` on the Xtensa target is **12,608 bytes** and lands in PSRAM.

Everything below is an estimate except the two rows marked measured. ESP32-S3 at 240 MHz, no
AEC (close-coupled transducers), no Bluetooth.

| | CPU | Internal RAM | Could live in PSRAM? |
|---|---|---|---|
| IDF base, static (**measured**) | - | 57 KB | no |
| WiFi + lwIP | - | ~50 KB | partly (`CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP`) |
| mbedTLS session, 16 KB in/out | bursty | ~40 KB | **yes** (`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`) |
| mumble client (**measured**) | low | 12 KB | **yes** - touched at network rate only |
| Opus encoder, 24 kHz SWB | ~20-30% | ~25 KB | no - codec hot loop |
| Opus decoder pool, 3 talkers | ~5-10% each | ~54 KB | no - codec hot loop |
| Task stacks: audio 48, ui 10, mumble 8, station 6, main 4 | - | ~76 KB | no |
| I2S DMA buffers + tx/rx rings | ~5% | ~20 KB | no - DMA |
| LVGL draw buffer, **1 x 5 lines** RGB565 (**decided**; single-buffered, ~35 ms per full repaint) | - | ~3 KB | no - SPI DMA source |
| LVGL heap: 48 KB pool, **measured peak 27.6 KB** over every screen | - | 0 (pool in PSRAM) | **yes - done** |
| Event loops, NVS, logging, slack | - | ~10 KB | - |

What is still to come, in internal RAM, against those 219 KB:

| | Internal RAM |
|---|---|
| Task stacks: audio **32 (measured scratch + margin)**, station 12, ui 10, main 4, IDF's own ~20 | ~78 KB |
| WiFi static rx/tx buffers (DMA, allocated at init) | ~16 KB |
| Opus encoder + 3-decoder pool (**measured**, fixed-point) | 68.8 KB |
| Audio frame buffers + decode scratch (internal) | ~10 KB |
| I2S DMA buffers | ~20 KB |
| LVGL draw buffer, 1 x 5 lines | ~3 KB |
| Event loops, logging, slack | ~10 KB |
| **Total** | **~206 KB against 206 KB** |

With the codec state measured rather than estimated, the projection **is at the line - 206 against 206**, with the
PSRAM policy already applied (TLS session, LVGL pool, the Mumble client, the snapshot, ring
buffers, the three jitter FIFOs and WiFi/lwIP's eligible buffers all in PSRAM). The levers if hardware disagrees, in order:

1. **The audio task stack is sized from a measurement**, not an estimate. libopus's scratch at
   this configuration peaks at **23.5 KB** (host canary measurement, 2026-10-25, an upper bound
   for the device's 32-bit pointers); with `VAR_ARRAYS` that scratch is on the task stack, so
   32 KB carries ~8 KB of margin. The bench confirms it with `uxTaskGetStackHighWaterMark`.
2. A decoder pool of 2 (-18 KB): two remote talkers at once instead of three. Sidetone is the
   raw mic mixed into the output and never touches a decoder, so it is unaffected.
3. libopus's pseudostack (`NONTHREADSAFE_PSEUDOSTACK`) with the scratch buffer in **PSRAM**:
   the task stack drops to ~16 KB and the 23.5 KB of scratch leaves internal RAM entirely,
   -32 KB, at a CPU cost that only hardware can measure (the S3's 64 KB data cache would hold
   most of the working set). With the buffer internal instead it saves only ~4 KB. Either
   way build it with `ENABLE_HARDENING`: **the plain pseudostack has no bounds check** and an
   overflow silently corrupts the heap; hardened, `PUSH` calls `CELT_FATAL("pseudostack
   overflow")`, which is how the 23.5 KB figure was bracketed. Only the audio task may call
   libopus under this option - already true of the design.

The two fixed costs that dominate are the **codec state (79 KB)** and the **audio task stack
(48 KB)**. Levers, in order of cheapness: LVGL draw buffers at 20 lines instead of 40 (-25 KB,
slower full-screen redraws, which only the splash does); a decoder pool of 2 (-18 KB, third
simultaneous talker dropped); libopus built with the pseudostack (-20 KB of stack, slightly
more heap). The data cache can be shrunk from 64 KB to 32 KB for +32 KB of DIRAM, but that
slows every PSRAM access, and the plan now leans on PSRAM - measure before pulling that one.

**Keep Opus state and I2S DMA buffers in internal SRAM** - PSRAM latency in the codec hot loop
costs more than the RAM is worth. Core 0 carries WiFi and TLS; core 1 carries I2S, the codec
and the audio pipeline.

Two traps that are cheap to avoid and expensive to debug:

- **Opus stack.** libopus with `VAR_ARRAYS` wants 15-25 KB of *stack* inside the encode call.
  Give the audio task 48 KB or build with the pseudostack.
- **WiFi modem sleep must be off.** Power save adds 100 ms+ of jitter and ruins the experience.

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
  cannot keep up with fixed-point libopus at 24 kHz, complexity 5.
- The device transport: esp-tls behind `mumble_transport_t`, in `station`, with the read
  timeout mapped onto `esp_tls_conn_read` + `select`.
- Whether M5Unified (via arduino-esp32 as a managed component) is the right way to get CoreS3
  board bring-up, or whether hand-written AXP2101/AW9523B init is less total weight. M5Unified's
  source is the reference either way.
- Grow-animation duration versus typical join latency on the target server - the animation
  should normally outlast the round trip so the gate is invisible.
