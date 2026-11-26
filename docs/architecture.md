# Software architecture

The shape of the code and, more importantly, the rules about how the pieces are allowed to
talk to each other. Written before the code; the sections dated 2026-10-25 record what was built
and where it departed from the plan.

## The force that shapes everything: three timing domains

This is not primarily a separation-of-concerns problem. It is a **real-time** problem, and the
module boundaries fall out of that:

| Domain | Deadline | What breaks if it slips |
|---|---|---|
| Audio | **Hard**, 20 ms, I2S DMA-driven | Clicks, dropouts, buffer underrun - instantly audible |
| Network | Soft, ~100 ms | Jitter, a late packet concealed by the buffer |
| UI | None | Nobody notices 50 ms |

A design that lets the UI thread touch the network, or the network thread touch I2S, couples a
domain with no deadline to one with a hard deadline. The specific failure that matters here:
**a wall-mounted station whose touchscreen freezes because the server stopped answering looks
broken**, even though audio and reconnection are working fine. That must be structurally
impossible, not merely avoided by careful coding.

## Component graph

ESP-IDF components are the module boundary, so the dependency rules are enforced by the build
rather than by discipline. An illegal `#include` fails to compile.

```
                         main/            init + wiring only
                           │
                      ┌────┴────┐
                      │ station │        coordinator: session state machine, policy, config
                      └────┬────┘
            ┌──────────────┼──────────────┐
            │              │              │
         ┌──┴──┐      ┌────┴────┐     ┌───┴───┐
         │ ui  │      │ mumble  │     │ audio │
         └──┬──┘      └────┬────┘     └───┬───┘
            │              │              │
            └──────────────┼──────────────┘
                           │
                     ┌─────┴─────┐
                     │ contracts │        shared types + handles, zero logic
                     └───────────┘
                           │
                     ┌─────┴─────┐
                     │    bsp    │        CoreS3: AXP2101, AW9523B, I2C bus, codec routing
                     └───────────┘
```

**The rule that matters: `ui`, `mumble` and `audio` never depend on each other.** They depend
only on `contracts` and `bsp`. Everything between them goes through `station` (control) or a
ring buffer handed to both at init (data). Express this in each component's `REQUIRES` and the
compiler enforces the architecture for you.

`contracts` depends on nothing - just `audio_frame_t`, `station_event_t`, `station_cmd_t`, and
the handle types. It exists solely to keep the graph acyclic.

This is verified, not assumed: adding `#include "mumble/mumble.h"` to `audio.c` fails with
`fatal error: mumble/mumble.h: No such file or directory`. ESP-IDF only puts a component's
include directory on the search path for components that list it in `REQUIRES`, so an illegal
dependency cannot be written by accident.

## Why a coordinator, and not three modules wired in main

Three subsystems is the right count. But "connected together in main" puts the hard part - who
owns *state* - either in `main` (which should be doing init, not policy) or implicitly in
whichever module reaches for it first. Two things need an owner and have no natural home in any
of the three:

1. **Session state.** Am I connected? Which channel am I in? Is the mic live? The UI renders it,
   the network changes it, audio is gated by it. If each subsystem keeps its own copy they drift.
2. **Policy.** Reconnect backoff, what a button press means in the current state, whether to
   transmit. This is the behaviour of the product and it belongs in one readable place, not
   smeared across three modules' callbacks.

`station` owns both. It is the only component that knows the others exist.

The second thing missing from a three-module split is **`bsp`**. CoreS3 bring-up - AXP2101
rails, AW9523B expander, taking the onboard ES7210 off the shared I2S bus - is a precondition
for *both* audio and UI, and belongs to neither. It also earns its boundary empirically: this
project has already changed target hardware twice. Everything above `bsp` should survive the
third change.

## Tasks

Three tasks, not one per component. `station` and `ui` could in principle share a task; they are
split because the UI does long blocking SPI transfers.

| Task | Core | Prio | Stack | Trigger | Owns |
|---|---|---|---|---|---|
| `audio` | **1** | 22 | 32 KB | I2S DMA, every 20 ms | I2S r/w, Opus enc+dec, jitter buffer, mixer, sidetone |
| `station` | 0 | 10 | 12 KB | command queue, client poll (20 ms) | Session state machine, policy, NVS config, the Mumble client (TLS socket, protobuf, voice framing, server model) |
| `ui` | 0 | 4 | 10 KB | 30 Hz tick, polled touch | Rendering, touch, screen stack |

**Audio is pinned to core 1 and everything else to core 0.** ESP-IDF puts the WiFi task at
priority 23 and the lwIP task at 18, both on core 0 - pinning audio to core 1 keeps the one hard
deadline off the core that WiFi can monopolise. This is the single most important scheduling
decision in the firmware.

One audio task handles **both** directions. Encode (~9 ms at 240 MHz, complexity 2) and decode
(~2-3 ms per talker) fit one 20 ms frame (`docs/protocol.md`, "CPU budget"), and a single task avoids a queue hop and a second 32 KB stack. Split it only if
measurement says to.

**The planned `mumble` task collapsed into `station`** (2026-10-25, `station_esp.c`). The Mumble
client is single-owner and not thread-safe, and its `poll()` is bounded (20 ms), so one task that
drains the command queue, polls the client, bridges the voice rings and ticks the state machine is
simpler than two tasks and a lock around the client. The TLS handshake runs on it, hence 12 KB.
In an update-mode boot (below) the client is never created and the task only ticks the core.

## Control plane and data plane are separate

The common mistake is one queue for everything. Audio frames at 50 Hz behind a UI redraw event
is how you get dropouts.

**Control plane** - low rate, small messages, `station` is the hub:

```
ui ──cmd──▶ station ──cmd──▶ mumble
                 ◀──event──
audio ◀──state── station ──state──▶ ui
```

Commands and events are small structs on FreeRTOS queues. `station` never blocks in a handler;
anything slow becomes a command to the task that owns it.

**Data plane** - 50 Hz, bypasses `station` entirely. `station` creates two ring buffers at init
and hands a handle to both `audio` and `mumble`; neither includes the other's headers.

```
mic ▶ I2S ▶ gate ▶ Opus enc ▶ [tx_ring] ▶ mumble ▶ UDP (or the TLS tunnel)
                              (8 packets, PSRAM)

UDP/TLS ▶ mumble ▶ [rx_ring] ▶ jitter ▶ Opus dec ×N ▶ mix ▶ +sidetone ▶ I2S ▶ ear
                 (16 packets, PSRAM; encoded, not PCM)
```

Buffer **encoded** packets, never PCM - a few hundred bytes per frame instead of a few KB.

## Multi-speaker mixing is a real requirement

Mumble servers do not mix. Each talker arrives as a **separate stream keyed by session id**, and
Opus decoders are stateful per stream, so N concurrent speakers means N live decoder instances
plus a mixer.

This costs more than the earlier single-decoder estimate; measured with the vendored
fixed-point libopus (`docs/protocol.md`, "Resource budget"):

| | |
|---|---|
| Opus encoder | 15.3 KB |
| Decoder pool, 3 concurrent speakers | 3 x 18.4 KB |
| **Codec state total** | **68.8 KB**, against the ~45 KB first assumed |

It fits only with the TLS session, the mumble client and the LVGL heap placed in PSRAM; the
codec state stays internal.

Three concurrent speakers is a policy choice, not a protocol one - on a layout intercom, more
than three people talking at once is already unintelligible. The pool is allocated at init and
leased by session id; a fourth talker is dropped rather than allocated for. Keep decoder state
in **internal** SRAM - PSRAM latency in the codec hot loop costs more than the RAM is worth.

## Session state machine

Owned by `station`, rendered by `ui`, driven by events from `mumble`.

```
BOOT ▶ WIFI_CONNECTING ▶ CONNECTING (TLS, Authenticate, ServerSync) ▶ READY
  │        │                   │                                        │
  │        │ no association    └──────── lost ──────────────────────────┘
  │        ▼                                  ▼
  │   WIFI_FAILED (config opens after the splash)   BACKOFF ──(1..30 s, doubling)──▶ WIFI_CONNECTING / CONNECTING
  └─ no SSID ▶ UNCONFIGURED (config opens after the splash)

update-mode boot:  BOOT ▶ WIFI_CONNECTING ▶ UPDATE  (serves /ota; no server, no audio)
```

`READY` is the only state where the mic may be live. Backoff doubles from 1 s to a 30 s ceiling
with no ceiling on attempts: six wall-mounted units must self-heal without anyone walking over
to them. Each state carries a `reason` for its status line (`docs/ui.md` §7).
Every transition is an event to `ui`, so the screen always shows the truth. Concretely, every
state except `READY` renders as the splash with a status line (`docs/ui.md` §2-3); only `READY`
shows the PTT buttons.

## The UI rule

**`ui` never calls into `mumble`, and never blocks on anything but its own rendering.** A tap
posts an intent to `station` and returns. `station` decides what it means in the current state
and issues a command. The screen updates when the resulting event arrives - not before.

Consequence: a dead server produces the splash with "Reconnecting" on its status line - a
screen that still answers a touch (opening configuration, which is how a bad WiFi setting gets
fixed) while `station` retries behind it. That is the behaviour this rule exists to buy.

The UI renders from a **snapshot** that `station` publishes - a small struct, double-buffered or
mutex-guarded with a sub-millisecond critical section. The UI never reads `mumble`'s live server
model, which is mutated on the network task.

## Testability: keep `mumble` host-buildable

The Mumble client is being written from scratch against no reference implementation. Varint
framing, protobuf round-trips, and the connect state machine are exactly the bugs that are
cheap to find on a Mac and miserable to find over a serial cable.

Transport is an injected interface - a struct of `connect`/`read`/`write`/`close` function
pointers (`mumble_transport_t`) - so `mumble` depends on no ESP-IDF header. This is built and
works: see "What exists" in `docs/protocol.md`. Then the same code links against a host unit test with
a mock or a real socket. This is worth the small indirection cost many times over.

**The station's Mumble bridge is platform-free too** (`station_bridge.c`, 2026-10-25): it owns the
client, maps its events onto `station_core`, and implements the core's `server_*` ops, with the
transports injected. So the whole station minus hardware runs on the host against the real
server: `make host-voice` starts a listener and a talker (`host/station_cli.c`), each joining
"Red" through its button with the PTT gate honoured, the talker speaking two seconds of tone
through the real codec over UDP, the listener decoding it - **101 audible frames for 100 sent**.
That exercises every component but `bsp` on the real wire.

**The Mac station** (`components/station/host/station_mac.c`, `make mac-app`) is the whole
station minus hardware as a macOS app, for research, testing and demos. Two threads of our own
mirror the device: the main thread owns SDL and LVGL (the UI task); a second owns the core,
the bridge and the Mumble client (the station task), so the blocking TLS connect never touches
the screen. SDL's audio callback is the audio task, paced by the sound card as I2S paces the
device. Four mutex-guarded queues - commands, events, capture packets, received packets -
stand in for the FreeRTOS ones, and the snapshot is copied under a mutex exactly as on the
device. Right-click, a two-finger trackpad swipe (which macOS delivers as horizontal wheel
motion) or `c` is the two-finger swipe; while an on-screen keyboard is up, the Mac's keyboard
types into it through `ui_key`. Configuration is a row of `stations.csv`
(`~/.ntrak-comms/stations.csv` unless `--csv`), written back on Save; WiFi is a mock that is
always up; `Enable remote configuration` re-executes the process with `--update-mode` and serves
the same page on `http://localhost:8080/` (`station_web_mac.c`, a small HTTP server over the
shared `station_web_api.c`; 80 needs root). **Nothing in shared code changed for it**: the device build was byte-identical before and after it landed, and that
is the standing rule for Mac-only changes.

`audio` is host-tested the same way: `audio_pipeline.c` (per-talker jitter FIFOs with concealment,
mixer, sidetone, volume, the PTT tail packet) runs against the vendored libopus in
`test_pipeline.c`, so the codec the device uses is the codec the tests use. Only `audio.c` (I2S
and the task) is device-only. `ui` runs on the host as the simulator and the Mac app. Only
`bsp` cannot, and should not try.

## Remote configuration and OTA: a boot, not a state

Six units on a wall get configured and updated over WiFi from a desktop. The design that fits
the memory budget is to make that a **separate kind of boot** rather than a mode a running
station enters:

- **Entering.** `Configuration > Enable remote configuration` sends `STATION_CMD_UPDATE_MODE`;
  the device glue writes a one-byte flag to NVS (`station/update`) and restarts. The Mac app
  re-executes itself with `--update-mode`, which is the same thing.
- **The remote-configuration boot.** `station_init` reads the flag; `main` then skips
  `audio_start`, the glue never creates the Mumble bridge, and the core is told
  `station_core_set_update_mode`. WiFi comes up as usual, and instead of connecting to the
  server the core enters `STATION_STATE_UPDATE` with the page's address as its reason - the
  splash reads `Remote config - http://192.168.26.41/` - and calls `ota_serve`, which starts
  `esp_http_server` on port 80 (`station_web_esp.c`; the JSON itself is `station_web_api.c`, which
  the Mac app serves too). Nothing was torn down to make room: the
  audio task's 32 KB stack, the I2S buffers and the TLS session simply never existed this boot,
  and the server, its 8 KB task and its buffers live in that space. The swipe still opens
  configuration, where the entry now reads `Disable remote configuration`: clear the flag,
  restart - which is when a changed WiFi setting takes effect.
- **The page** (`components/station/web/index.html`, embedded in flash with the club logo) is
  built entirely from `GET /api/schema`, which is `contracts/station_schema.c` serialised: every
  configurable field with its key, label, group, kind and limits. The touch UI's Channel and
  Audio panes render from the same table, and `test_station` checks that every `station_field_t`
  has an entry that round-trips through `station_config_set_field`. **A field added to the
  schema therefore appears on the page and in the panes without touching either.** The page
  reads `GET /api/config` and `GET /api/state` (address, version, memory, headset, the WiFi scan
  and the server's channel list as last seen - cached in NVS at every sync, since this boot
  never connects), posts the whole form back to `POST /api/config` as `SET_FIELD` commands and a
  `SAVE_CONFIG` through the same queue the touch UI uses, runs a scan with `POST /api/scan`, and
  ends the mode with `POST /api/restart`. The core does not reconnect on a save in this mode,
  so a new WiFi password cannot cut the session that set it.
- **The upload.** `POST /ota` streams a signed image into the inactive slot through
  `esp_ota_begin/write/end`; the page's Firmware card and `make ota HOST=<ip>` both use it. On
  success the flag is cleared and the station restarts into the new image; on any failure the
  running firmware is untouched and the page says why.
- **Signed images.** `CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT` + RSA-3072: the build appends a
  signature block (`make ota-key` makes the key once; it is gitignored and must be backed up),
  and `esp_ota_end` rejects an image whose signature does not verify against the public key in
  the *running* app's own signature block. So the key that signed what a station runs is the
  only key it accepts, from the first USB flash onward; changing keys means a USB flash. Secure
  Boot proper (which burns eFuses and cannot be undone) is not enabled.
- **Rollback.** `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`: a new image boots once as
  PENDING_VERIFY. The core calls `app_healthy` on its first ServerSync and the glue marks the
  image valid; if five minutes pass without one, the glue restarts and the bootloader boots the
  previous image. A broken build therefore costs one reboot, not a ladder.

The page is styled after the club's site - white, a light-blue header band with the logo,
Bevan headings in orange, green pill buttons - and needs nothing from the internet but the two
fonts, which it falls back from. Costs: ~115 KB of flash for the HTTP server, cJSON, the page
and the logo, and 0 bytes of internal RAM in a normal boot. The partition table has had two 3 MB
slots since the scaffold; the signed image is 1.7 MB.

## Time and logging

**SNTP.** lwIP's client, through `esp_netif_sntp`, started by the device glue at the first
WiFi-up and left running (one request an hour). The server DHCP offers (option 42,
`CONFIG_LWIP_DHCP_GET_NTP_SRV`) takes the first slot; the configured `ntp_server` (default
`pool.ntp.org`) is the fallback, and also the first slot until DHCP overwrites it. The stations
have no battery-backed clock, so every boot starts in 1970 and the first sync is a step; after
that `smooth_sync` slews. The sync callback runs on lwIP's task and only raises a flag; the
station task logs the first sync and republishes status so the root pane's `Clock:` line fills
in. The `timezone` field is a POSIX TZ string applied with `setenv("TZ")` + `tzset()` at boot and
on save; the UI formats local time itself from `time()`. Nothing waits for the clock - the TLS
link pins a fingerprint, so there is no certificate validity to check.

**Syslog.** `station_syslog.c` is platform-free and host-tested: RFC 5424 framing (`<PRI>1 TS
HOST APP - MSGID - MSG`, facility local0, HOSTNAME the station name made safe, TS `-` until the
clock is set), MSG a run of `key="value"` pairs with quotes and backslashes escaped. Lines come
from one place - the core's `publish` op in the device glue, where every event already passes -
plus the glue's own moments: `boot` (version, reset reason, mode, pending-verify), `wifi`
(`event="joined"` with the access point's BSSID, channel and dBm, at every association), `config`
(every changed field with its new value, the WiFi password as `***`, diffed through the schema),
`remote_config` enter/leave, `ota` written/rejected, `rollback` confirmed, `time` synced. Events
map to MSGIDs `state`, `join`, `ptt`, `talker`, `error`; status ticks, scans and channel-list
refreshes are not logged. Transport is one UDP socket opened lazily (a failed lookup retries a
minute later), `sendto` from the station task, never from `audio`. **Syslog to** picks the
destination (`station_syslog_dest`): Off; **The server** - the address of the server the station
connects to, configured or found by discovery (`snapshot.server_addr`, kept after a loss), at port
514, where the server shows the lines in its page's log (`docs/server.md`); or **Address** - the
Syslog host and port. The glue re-derives it on every event, so a server found at a new address
is followed; with The server, lines before the first connection attempt go nowhere. The Mac app sends the same lines (`nc -ul 514` to watch). Cost: ~0.5 KB of internal RAM for
the socket, ~5 KB of flash.

## What `main` does

Nothing but ordering, and it should stay short enough to read in one screen:

```
bsp_init()        PMIC rails, I2C, expander, ES7210 off the bus, Module Audio up
station_init()    ring buffers, queues, snapshot; NVS config; WiFi; the core starts the boot flow
audio_start()     I2S + codec + the audio task - skipped in an update-mode boot
ui_start()        LCD, touch, LVGL, the UI task
station_start()   the station task
```

Then one log line with the free internal and PSRAM heap - the first number the bench reads.

If `main` grows a decision, it belongs in `station`.

## Open decisions

Settled by the UI spec on 2026-10-25 (`docs/ui.md`):

- **UI toolkit: LVGL on `esp_lcd`.** Not M5GFX.
- **All control is the touchscreen.** The physical button is dropped. Press-and-hold PTT on four
  buttons; no VAD.
- **Channel model: join on first press, transmit on hold or re-press.** The station hears only
  the joined channel. `VoiceTarget` rejected - see `docs/protocol.md`.
- **The join gates the transmit**: `station` opens the mic only after the server confirms the
  new channel, never on the animation alone.
- **Storage: NVS** for all configuration, including the server address under the Audio pane.

Still open:

- Whether `station` and `ui` genuinely need separate tasks. The splash animation (a 1-3 row
  strip at ~48 Hz) and the grow animation argue for keeping them separate: continuous rendering
  during exactly the windows when `station` is doing network work.
