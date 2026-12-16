# The server

A Mumble server for the six stations, running on a **Seeed XIAO ESP32-C6** as a WiFi client on
the layout's network, or on a **Waveshare ESP32-P4-ETH** on wired Ethernet with a Tailscale
client. It is a second firmware in this repository (`server/`), one source tree built for
either board: the XIAO through the `server-*` Makefile targets, the P4-ETH through `server-p4-*`. It serves the stations first: desktop Mumble clients
must be able to connect, join and talk, but features only they would use are left out.

## The boards

The build's target picks the board (`server/main/board.h`): `esp32c6` is the XIAO, `esp32p4`
the P4-ETH. Each board says what it has - WiFi, Ethernet, Tailscale, a status light, a button -
and the server starts only those parts. Settings tagged with a capability in the settings table
(`SCF_CAP_*`) exist only on boards that have it: the page, `/api/schema`, `/api/config` and a
save all leave the others out, so the XIAO shows no Tailscale settings and the P4-ETH no WiFi or
status light. `sdkconfig.defaults` is shared; `sdkconfig.defaults.esp32c6` and `.esp32p4` hold
each board's own (flash size, partition table, console, PSRAM, Ethernet).

### Seeed XIAO ESP32-C6

Read from the bench unit with esptool: **ESP32-C6FH4** (QFN32, revision v0.1), one RISC-V core
at 160 MHz, 512 KB of SRAM and no PSRAM (the C6 has none), **4 MB of flash** in the package,
40 MHz crystal, the USB-C connector on the chip's USB Serial/JTAG.

The RF path runs through an antenna switch the firmware drives: GPIO3 low powers it and GPIO14
selects the antenna, low for the ceramic one on the board and high for the U.FL connector
(Seeed's board file in espressif/arduino-esp32, `variants/XIAO_ESP32C6`). `server/main/board.h`
holds the choice. The user LED is GPIO15.

### Waveshare ESP32-P4-ETH

Read from the bench unit: **ESP32-P4NRW32** (revision v3.2), two RISC-V cores at 400 MHz,
**32 MB of PSRAM** in the package, **32 MB of flash** (GD25Q256), the USB-C connector on UART0
through a CH343P, which resets the board when the port opens. `partitions_p4.csv` gives two OTA
slots of 4 MB; the rest of the flash is unused.

Ethernet is the P4's own EMAC with an **IP101GRI** PHY on RMII, wired to ESP-IDF's P4 defaults
(MDC 31, MDIO 52, PHY reset 51, the PHY's 50 MHz clock into GPIO50), PHY address 1. Verified on
the bench: 100 Mbit/s full duplex, DHCP. The board has **no WiFi radio, no user LED** (its only
light is power) **and no usable button**: BOOT is GPIO35, which is also the Ethernet transmit
line TXD1, so the firmware cannot read it. Firmware upload opens after a power-on or its RESET
button (see "Opening firmware upload").

With no radio, the RNG has true entropy only while the SAR ADC runs; the bootloader turns it
off before the app starts, so the P4-ETH build turns it back on at the top of `app_main` and
leaves it on - the TLS key made on first boot, every TLS session and Tailscale's keys draw on
it, and nothing else uses the ADC.

Sockets: Tailscale holds about four (WireGuard, STUN, the coordination server, the relay), so
`control.h` keeps 16 back instead of 10 and the P4-ETH takes **38 users** to the XIAO's 44.

Audio, from the schematic: an **ES8311** codec on I2C (SDA 7, SCL 8, address 0x18) and I2S
(MCLK 13, BCLK 12, LRCK 10, the codec's DAC input on 9, its ADC output on 11), into an
**NS4150B** amplifier on 5 V whose enable is GPIO53 (pulled low: off until driven), driving
the 2-pin MX1.25 **SPK** connector. An analog microphone feeds the codec; it is not used. The
server plays the channels picked on its page there (see "The PA system").

## Decisions

- **TLS.** 1.2 only, one cipher suite (ECDHE-ECDSA-AES128-GCM-SHA256), P-256 only. The key is
  ECDSA P-256, made on the device at first boot with a self-signed certificate and kept in NVS
  (namespace `tls`); its SHA-256 is what stations pin. The certificate carries basic constraints
  (not a CA), key usage (digital signature) and extended key usage (TLS server). Firmware before
  2026-12-16 made it with none, and mbedTLS then writes an empty extensions field: invalid DER
  that OpenSSL and desktop Mumble accept but Apple's TLS rejects, so Mumble for iOS failed with
  "OSStatus error -9810" (the server logs `tls event="handshake_failed" ... reason="SSL - The
  connection indicated an EOF"`: the phone hangs up mid-handshake). Such a certificate is kept,
  since stations pinned it; the page's Certificate card says so and offers **Make a new
  certificate**, which signs a new one with the same key, used from the next restart. Its
  fingerprint differs, so stations that pinned the old one must pick the server again. No client certificates are requested,
  there is no session cache and no renegotiation, and one handshake runs at a time.
- **Dynamic TLS buffers** (`CONFIG_MBEDTLS_DYNAMIC_BUFFER`). A connection holds its 16 KB
  receive and 4 KB send buffers only while a record is in flight, so an idle client costs a few
  KB instead of ~37. This is what makes many clients possible; milestone 0 measures it.
- **As many clients as memory allows.** No small fixed limit: a client is refused only when
  free heap is below a reserve kept for one handshake, the web page and OTA.
- **Compatibility.** The server announces protocol 1.4, so Mumble 1.5 desktop clients use the
  legacy UDP framing the stations speak. Permission queries are answered "enter, speak, text
  everywhere"; avatars, comments, positional audio, channel listeners, whispers, registration
  and ACLs are not supported. Voice target 31 (loopback) is.
- **Channels.** A flat list: Lobby and up to 8 sub-channels, by default Red, Blue, Green and
  Purple; no links. An option, on by default, lets Lobby hear every channel: a talker in Red
  is also sent to everyone in Lobby, while Lobby's talkers reach only Lobby. Channel changes
  take effect on restart.
- **Addressing.** DHCP, and discovery (below): stations need no address configured.
- **Administration.** The web server is always on, port 80, no password (the server is a
  low-value device on a trusted network). Configuration, live status, and OTA with rollback,
  open only to someone at the server - physical presence instead of signed images (see
  "Opening firmware upload").
- **WiFi power save is off** (XIAO). Every voice packet crosses the air twice.
- **Tailscale on the P4-ETH only.** Mumble clients outside the layout's network reach the
  server over a tailnet; the stations stay on the LAN. Discovery and mDNS stay LAN-only.

## Milestones

0. **The memory measurement.** WiFi, the web server and a TLS listener that holds connections
   open and echoes what it receives. `make server-load HOST=<ip>` opens clients one at a time,
   reads the heap from `/api/heap` after each, holds them all with a message every 5 s, then
   closes them and checks the heap returns to where it started.
1. Shared protocol pieces (protobuf, varint, OCB2-AES, message ids) split out of
   `components/mumble`; the server core, platform-free, running on the Mac against the
   stations' CLI and a desktop client. See "Milestone 1" below.
2. The C6 port: the real stations connect. See "Milestone 2" below.
3. Configuration page, status, OTA, a setup access point when WiFi cannot join. See "Milestone 3".
4. Syslog, NTP, deployment notes. See "Milestone 4".

## Milestone 0 results (2026-11-25)

The bench XIAO on the `ONT` network, the built-in antenna, `make server-load` from a Mac on
the same network:

| | |
|---|---|
| Free heap with WiFi, the web server and the TLS listener up | 295.5 KB (largest block 278 KB) |
| Each connected client, held 30 s with a message every 5 s | **1,880 B** (40 clients, none lost) |
| Handshake | 58-127 ms (ECDHE and ECDSA on the C6's ECC accelerator) |
| A handshake's transient | ~10 KB above the settled cost |
| After every client left | within 32 B of the baseline; the largest block recovers |

Memory alone would allow ~135 clients above a 40 KB reserve. **Sockets run out first**: at 44
clients the 48 lwIP sockets were gone (TLS listener, web listener and its control socket, one
page request) and the web page could not answer. lwIP numbers its sockets below `FD_SETSIZE`
(64) for `select()`, so ~60 sockets and ~50 clients is the ceiling of this design. Admission
must therefore count sockets as well as heap, keeping some back for the web page.

Open: the lowest free heap since boot was 151 KB, ~63 KB below the 43-client level. It
happened when the 44 connections were dropped at once by a crashed test script, and is not
explained yet; a resettable low-water mark is the next build's instrument.

**A reset over USB from the Mac can leave this C6 in the ROM's download mode** ("waiting for
download"). A plain `server-flash` has restarted it into the firmware; the stuck cases followed
a second esptool run (`server-flash-config`) and the serial monitor's own reset. If the LED
stays dark after a flash, press the XIAO's RESET button (the stations behave the same way). `server-log` therefore attaches without resetting, and the
firmware prints a status line every 10 s until WiFi is up, then every minute.

## Milestone 1: the core, on the Mac

- **`components/mumble_wire`** holds what both ends share: protobuf, Mumble's varint, AES-128,
  the OCB2 cipher (nonces named encrypt/decrypt, so either end can hold it), the message ids and
  the voice packet layout (`wire.h`). The station's image was byte-identical in size before and
  after the move.
- **`server/components/server_core`** is the server, free of ESP-IDF. The glue hands it
  plaintext from each TLS connection (`srv_conn_open`, `_data`, `_closed`), datagrams from the
  voice port (`srv_udp`) and a tick; it answers through `srv_ops_t`. It is not thread-safe: the
  device glue will hold a mutex around every call, so a voice task can pre-empt the control
  task between calls. `ops.tcp_close` only asks; the glue closes later and then reports it.
- **What it does.** On Authenticate: CryptSetup (a fresh key and nonces), CodecVersion (Opus),
  every channel, every user, the newcomer's UserState to all, ServerSync, ServerConfig - the
  order Mumble's own server uses. A name already connected replaces the old session (a station
  reconnecting before its old connection times out). UserState moves and self-mute/deaf are
  relayed; text goes to the channels and users named; Ping is answered with the UDP cipher's
  counters; a client's CryptSetup resyncs or asks for the server's nonce; PermissionQuery is
  answered "everyone may", less Enter on a channel whose access token the client lacks ("Access
  tokens" below); channel edits and kicks are refused. Voice is validated, stamped with
  the talker's session and sent over UDP to clients whose UDP works (an address is learned by
  whichever user from that IP can decrypt the datagram) and through the tunnel to the rest.
  Target 31 loops back; whispers are dropped; the 12-byte server-list ping is answered. Nothing
  heard for 30 s drops a client.
- **Control messages over 2 KB are skipped unread** (avatars and long comments from desktop
  clients). A message wholly inside one TLS read is handled in place; only one split across
  reads is gathered into a buffer the size of that message, freed straight after.
- **Tests.** `make server-test` runs the core against the stations' own client in one process
  (memory pipes for TLS and UDP): sync, channel paths, isolation, Lobby hearing its channels,
  UDP learning, the user limit, name replacement, split frames, oversized messages, text,
  loopback, refused channel edits, live channel edits, access tokens, the list ping, the timeout. `make server-itest` runs the
  stations' host CLIs through `make server-run`: 25/25 packets over UDP, and two whole stations
  (codec included) decoding 101 frames of a 2 s transmission.
- **Fixed on the way:** the station CLI's talk sequence holds the button, which since latching
  PTT became the default only joins; it now configures its station as momentary.

## Milestone 2: the core on the XIAO (2026-11-25)

- **Tasks.** `control.c` accepts TLS connections, one handshake at a time and outside the
  core's lock (a handshake is 60-130 ms of ECC), then feeds each connection's plaintext to the
  core under the lock. `voice.c` owns the UDP socket on a higher-priority task and takes the
  lock per datagram. Every TLS read or write on an established connection happens under the
  lock too: the core writes to connections from either task, and mbedTLS contexts are not
  thread-safe. A client that stops reading for 100 ms is dropped rather than stalling voice.
- **Admission.** lwIP has 58 sockets, the most IDF allows (it asserts 6 descriptors below them
  for the console); 10 are kept back, leaving 48 connections, and the core's limit is 44 users
  so that a full server can still say so. A client is also refused below 40 KB of free heap.
- **Status.** `/api/status` lists the users (channel, UDP or tunnel, talking, idle time, UDP
  counters); the serial status line adds the user count and the two tasks' spare stack.
- **The LED** (XIAO, `status_led.c`) breathes slowly while all is well, glows steadily while someone
  talks, blinks quickly without WiFi, and is dark when the firmware is not running.

Measured with `make server-load` logging in real Mumble clients (Version, Authenticate, a
Ping every 5 s):

| | |
|---|---|
| Free heap with the server up, no users | 273 KB (largest block 258 KB) |
| Each logged-in user | **2,480 B** (TLS, socket and the core's state) |
| 44 users held 30 s | none lost; the 45th refused with "Server is full" |
| After every user left | within 268 B of the baseline |
| Handshake | 57-129 ms |

`make host-itest` and `make host-voice` against the XIAO: 25/25 packets over UDP, and two
whole stations decoding 101 frames of a 2 s transmission.

**The transient when many users leave at once, found and reduced.** With 44 users leaving 50 ms
apart the lowest free heap first fell to 58 KB, ~100 KB below the 44-user level. Each
departure sends a UserRemove to everyone left, and IDF builds lwIP with
`LWIP_NETIF_TX_SINGLE_PBUF`, under which every TCP segment's pbuf is allocated at the MSS
(1440 by default) however little it carries, and held until acknowledged - 43 tiny records
held 65 KB. lwIP's oversize option cannot be turned off in that mode, so the MSS is now 536
(TCP's minimum), and `control.c` coalesces consecutive writes to one connection into one TLS
record per locked call (a newcomer's ~55-message sync is one record). Measured again: leaving
no longer dips at all; the lowest point, 82 KB, now comes while the server is full (the last
logins and the pings), twice the admission reserve.

## Milestone 3: administration (2026-11-25)

- **Configuration in one table** (`server/components/server_config`, platform-free,
  `test_config`): key, label, group, kind, limits, help and NVS location for every setting -
  WiFi (network with a scan, password, antenna), Server (welcome text, admin password - see
  "The admin password" - maximum users, maximum bitrate, Lobby hears all channels), Channels
  (server name, Lobby, channels 1-8 and their access tokens), System (time
  server, time zone, syslog host and port, accept syslog from stations, status light),
  Tailscale (auth key, device name). A board shows only the rows for parts it has (see "The
  boards"). Channel names are checked: present, unique under Lobby,
  no '/' (stations use it in paths). The device loads and saves NVS through the table
  (`config_nvs.c`); `tools/server_provision.py` writes the same keys from `server.csv`.
  Changes apply on restart; the page says when saved changes are waiting for one. The
  Channels group is the exception: it is marked live in the table and left off the form,
  because the "On the air" card edits it while the server runs (see "Editing channels").
- **The page** (`server/main/web/index.html`, embedded, the stations' look and logo): "On the
  air" - every channel with who is in it, UDP or TCP, talking, and each user's address on
  hovering over the name - refreshed every 2 s; the
  certificate fingerprint with a Copy button; the settings, rendered from `/api/schema`;
  firmware upload; restart. Passwords (WiFi, the Tailscale key, the admin password) are never
  sent to the page: an empty field keeps one, the page knows only whether each is set, and a set
  one has a "Remove it" box (sent as `null`). The access tokens are password rows in the table
  too, so `/api/config` never carries them either.
- **OTA with rollback.** `POST /ota` (the page's Upload, or `make server-ota HOST=`)
  writes the inactive slot, while upload is open (see "Opening firmware upload"); `esp_ota_end` checks the
  image's header, chip and SHA-256. A new image is confirmed after a minute with the network (WiFi
  or Ethernet); one that never gets an address restarts after five minutes and the bootloader
  returns to the old one. A restart from the page within
  that minute confirms it first: it has just served the page, and without that the bootloader
  would treat the unconfirmed image as failed and undo the update. Measured: 1.18 MB in 44 s over
  WiFi; the certificate (in NVS) survives, so stations' pins do too.
- **The setup network** (XIAO). With no network configured, or none joined within two minutes, the
  server also opens `ntrak-server-XXXX` (open; the MAC's last two bytes) with the page at
  `http://192.168.4.1/`, retrying its network every 30 s (retrying at once keeps the radio
  hopping channels and the setup network unusable); it closes once the network is joined.
  The LED blinks slowly while it is open.

## Milestone 4: time and syslog (2026-11-25)

- **Time.** SNTP with DHCP's server (option 42) first and the configured one as fallback,
  smooth after the first set, the POSIX time zone from the configuration. The page shows the
  local time. Measured: set 8 s after boot.
- **Syslog.** RFC 5424 over UDP in the stations' format (`srv_syslog.c`, `test_syslog`),
  facility local0, `key="value"` messages, MSGIDs `boot`, `join`, `leave`, `move`, `talk`
  (`event="start"`/`"stop"`), `config` (every changed key; passwords and keys as `***`), `ota`,
  `rollback`, `restart`, `time`, `certificate`, `setup`, `wifi`, `channel` (added, renamed, removed, locked, opened), `pa` and `web` (the admin password: unlocked, refused), plus every console line
  under its tag (see "The log"). Lines are formatted where the event happens - often inside the
  core's lock - and queued; a priority-1 task resolves the host (every ten minutes) and sends,
  so DNS never holds up voice. With no host configured nothing is formatted.

## The LED and the button

The XIAO's BOOT button (GPIO9, the C6's boot strap; read only once the firmware runs - held
through a reset it puts the chip in download mode instead) has two uses (`button.c`):

- **A short press** (under a second) blinks the **last number of the server's address** on the
  LED, digit by digit: 228 is two blinks, a pause, two, a pause, eight; a 0 is one long blink.
  The rest of the address is the network's. Without WiFi it blinks the setup network's 1
  (192.168.4.1).
- **Held for 3 s** and released, **firmware upload opens for ten minutes**: the page's Upload,
  or `make server-ota HOST=` (as after a power-on; see "Opening firmware upload"). While upload is open the LED pulses twice every two seconds.
- **Held for 10 s** and released, **the setup network opens for fifteen minutes** even with WiFi
  working (upload does not open): join `ntrak-server-XXXX` and open `http://192.168.4.1/`, for
  when nobody knows the server's address or its network has changed. The LED blinks slowly while
  it is open.

The button acts when released, by how long it was held; the LED flashes as each threshold passes
(three at 3 s, ten at 10 s), so you know when to let go. Its blinks show even with the Status
light setting Off: a person asked for them.

The ESP32-C6 has no Hall effect sensor (the original ESP32 had one; the S2, S3, C3 and C6 do
not), which is why the very long hold, not a magnet, opens the setup network.

## Bitrate

**Maximum bitrate** (Server group, 8-144 kbps, default 72) is the per-user limit the server
announces in ServerSync and ServerConfig (`max_bandwidth`), packet overhead included. A station
subtracts its overhead - 49 bytes × 50 packets/s, about 20 kbps - and encodes at the smaller of
that and its own Bitrate setting (at most 128 kbps), so 144 lets a station run at ~124 kbps.
Desktop Mumble clients honour it the same way. The server does not decode audio, so a higher
limit costs it no memory (a 144 kbps packet is ~400 bytes, inside its 1,500-byte datagram and
2 KB message buffers); what grows is WiFi airtime, ~160 kbps per listener per talker.

## Voice capacity

`make server-voice-load HOST=<ip>` connects the stations' own client many times into one
channel and has 1, 2, 3 ... of them talk at once, each a 20 ms Opus frame every 20 ms at a
station's settings (24 kHz mono, 32 kbit/s, constant: 80-byte frames), a chime of its own note
so a person in the channel hears the crowd. `TALKERS=` (default 12) clients talk, `LISTENERS=`
(2) more only listen, each step lasts `SECONDS=` (10); `CHANNEL=` is a channel id, 0 (the root,
which Lobby does not hear) by default - a channel under Lobby lets someone in Lobby listen in.
Every client measures each stream's loss and its trip through the server (one process, one
clock). A stream is clean below 1 %
of frames lost or more than 60 ms behind its fastest. The cost is per copy sent: a talker is
copied to everyone who hears its channel, so the limit is talkers x listeners, not talkers.
Measured on the P4-ETH from a Mac wired to the same switch (2026-12-16), with the voice
task's own counters (`voice` lines in the log while it is at least 20 % busy):

| P4-ETH | Per relayed packet | Most it relays | 32 listeners in one channel |
|---|---|---|---|
| AES in C (\*) | 420 us (360 of it OCB2) | ~2,300/s | 2 talkers clean, 3 not |
| AES engine | 92 us (`sendto` 57) | ~10,400/s | 6 clean, 8 not |
| + lwIP core locking, IRAM | 77 us (`sendto` 43) | ~12,500/s | 6 clean, 8 lose 2 % |
| the same, listeners on the tailnet | 145 us (`sendto` 110) | ~6,600/s | 4 clean, 6 not |

(\*) From the Mac over WiFi with 26 listeners; the server was the limit there (its voice task
96 % busy, the Mac's link not yet full).

Past the limit the voice task is 98 % busy and frames are dropped, never late: the trip
through the server stays 1-3 ms (median) while clean. No send ever failed. The limit is
talkers x listeners: everyone in a channel of 16 could talk at once. A listener over the
tailnet costs about twice one on the LAN: WireGuard (ChaCha20-Poly1305, in C - the P4 has no
engine for it) seals each copy inside `sendto`, ~67 us more. (From a Mac on 2.4 GHz WiFi
through two routers the WiFi saturated near 4,000-5,000 packets/s first; the tool counts the
Mac's own UDP drops for that reason.)

The voice task does all of this on one core, under the core's lock. Splitting the sending onto
the P4's second core was estimated at ~23,000/s on the LAN and ~9,000/s on the tailnet, and
not done: the capacity above is more than the layout needs.

**The AES engine** (`aes_hw.c`). Every relayed packet is sealed once per listener, and the
portable AES in `mumble_wire` spends ~29 us a block on the P4 against 1.3 us on the chip's
engine in register mode (IDF's ECB call sets up a DMA transfer per block, which costs more
than the C). At boot the engine is checked against the C on known and random blocks, both
ways, and used only if they agree (`aes event="engine"` in the log, with both timings);
`mumble_wire` takes it as a backend (`aes128_use`) and stays portable. The engine is claimed
once per packet through IDF's AES lock, which mbedTLS shares. On the P4 lwIP also runs with
core locking (`sendto` does its work in the voice task instead of a round trip to the lwIP
task) and its hot paths in IRAM. The XIAO build has the same AES code; it has not been run
there yet.

## The antenna

The XIAO has a ceramic antenna on the board and a U.FL connector for an external one; GPIO14
picks between them. The **Antenna** setting (WiFi group) is **Automatic** by default, or fixed to
**Built-in** or **External**. Automatic measures the network on both antennas - a scan for its
name on each, ~3 s together - **before joining**, at start-up and **whenever WiFi is lost**, when
nobody can be connected anyway; it uses the external antenna only if it is at least 4 dB
stronger, so an empty U.FL connector, which hears almost nothing, never wins. ESP-IDF's own
automatic antenna mode is not used: its documentation says it is not recommended. The page's
status line shows the signal and the antenna in use (with the last measurements on Automatic),
and each survey writes a `wifi` line to the log.

The server joins **the strongest access point** with the network's name (a scan of every
channel, sorted by signal) rather than ESP-IDF's default, the first one found: on a mesh network
the first can be a far node. Measured on the bench: −81 dBm with the default, −45 dBm sorted.
Each join writes a `wifi` line naming the access point, its channel and the signal.

## The log

The page has a **Log** card: the last syslog lines (64 on the XIAO, 1024 on the P4-ETH, whose
ring is in PSRAM), newest first, refreshed every 2 s, with a filter box. It holds the server's
own lines whether or not a syslog host is set (boot, join, leave, move, talk, config, ota,
rollback, restart, time, certificate and the console's tags: tls, identity, aes, voice, ethernet,
tailscale and the rest) and, with **Accept syslog from stations** on
(the default), every line a station sends to UDP 514 on the server.

**Everything the firmware prints goes there too.** `logsink_init`, at the start of `app_main`,
puts a hook in front of ESP-IDF's console writer: every info, warning and error line from any
part of the firmware - the server's code, ESP-IDF's drivers and WiFi, mbedTLS, the Tailscale
client - still goes to the serial port and is also copied into the log and to the syslog host,
with its tag as the MSGID (`W (1234) tls: ...` becomes MSGID `tls`, severity warning). The hook
only formats and queues; a task parses and stores, so a task with little stack can log safely.
The core's `event` lines are not copied, since the structured join/leave/talk lines already
cover them. A failed TLS handshake is one of these: `tls` with the client's address, mbedTLS's
error code and its text, so a client that cannot connect shows why without a serial cable.
Lines printed before `app_main` (the bootloader, ESP-IDF's start-up) are on the serial port only. Each line is
parsed from RFC 5424 into time, source, event and message; warnings and errors show in red.
With a syslog host configured, the received lines are forwarded there as they are, beside the
server's own (never back to the server itself). The ring (`srv_logring.c`, `test_logring`)
is ~15 KB on the XIAO; one UDP socket on port 514 both receives and forwards. `GET /api/log?after=N`
returns the lines after N, streamed a line at a time.

A station sends to the server when its Syslog host setting is the server's address.

## Discovery

Stations find the server themselves: **a station whose Server setting is empty broadcasts a
probe** to UDP port 64738 before each connection attempt, three times over 1.5 s, and collects
the answers (`components/mumble_wire/discovery.h`):

    probe  "NTRK?" version(1) nonce(4)
    reply  "NTRK!" version(1) nonce(4) port(2) users(2) max_users(2) sha256(32) name_len(1) name

The server answers from its voice socket, so discovery costs it nothing. **With a certificate
pinned** (`cert_fp`), a station connects only to the server whose certificate matches, wherever
DHCP has put it - several servers on one network, or a stranger's, cannot capture it - and stops
listening as soon as it answers. **With none pinned**, a station connects to a server only if it
is the only one that answered. If several answer it connects to none and waits for a choice: the
status reads "Not configured - 2 servers found - choose one", configuration opens on its own
at boot (`docs/ui.md` §2), and the Server pane lists the servers found. Picking one pins its
certificate, so from then on the station follows that server. Finding nothing is a failed
connection like any other, retried with backoff. While searching the station's status reads
"Connecting - finding the server"; once connected, "Ready - ntrak at 192.168.67.228" (the
server's name is its root channel). A typed address still wins over discovery.
`station_cli auto` uses the same code (`components/station/station_discover.c`, BSD sockets on
both platforms). macOS does not hand a machine's own broadcasts back to it, so a station and a
server on the same Mac cannot find each other; on the layout they never share a machine.

The server also **advertises over mDNS** on the LAN (Espressif's `mdns` component): `_mumble._tcp`, which
desktop Mumble lists under its LAN servers, `_http._tcp` for the page, and the name
`ntrak-server.local`.

## Tailscale

The P4-ETH runs **MicroLink** (`camm2325/microlink`, MIT and BSD-3-Clause), a Tailscale client
for ESP32, on the regular Tailscale service. It starts once Ethernet has an address and gives
the server a tailnet address on an ordinary lwIP interface, so the Mumble port, voice over UDP
and the page all answer on it with nothing in the server aware of Tailscale. Verified on the
bench: TCP and UDP 64738, the page and ping over the tailnet, 5-8 ms from a Mac on the same LAN;
desktop, iOS and Android Mumble over the tailnet. The tailnet's access rules apply to what
reaches the server. A listener over the tailnet costs the server about twice one on the LAN
(see "Voice capacity").

The page's Tailscale card holds both the state and the two settings. At its top it says what
Tailscale is doing: the tailnet name and address once joined, the login link while it waits for
one (only once the page is unlocked, when an admin password is set: the link would join the
server to whoever's tailnet follows it), or that Tailscale refused the key. Below are **Auth key** (write-only, like the WiFi
password: never sent back, an empty field keeps it, "Remove it" clears it) and **Device name**
(default `ntrak-server`), saved with the rest of the settings. With a key the server joins by
itself; turn off key expiry for the device in the admin console, or it drops off the tailnet when
the key expires. With no key, Tailscale hands out a login link, shown until someone signs the
server in. The status line in the log and
syslog (`tailscale`, `ethernet` MSGIDs) carry the same.

**Join another tailnet**, a button on the card (confirmed first), moves the server to a different
tailnet, or signs it in again from scratch. It removes the auth key (which would rejoin the same
tailnet) and has the client start over as a new device: MicroLink stops, its keys are erased
(`microlink_factory_reset`, NVS namespaces `microlink`, `ml_config` and `ml_peers`) and it
starts again, so Tailscale hands out a fresh sign-in link, shown on the card once the page is
unlocked. `POST /api/tailscale/forget`, behind the admin password; the work happens on the main
loop's next Tailscale tick, since stopping MicroLink may wait up to 30 s for its tasks, and the
card says "leaving the tailnet" meanwhile. Mumble clients on the tailnet drop until it is signed
in again; the LAN is not affected and nothing restarts. MicroLink has no logout, so the old
tailnet keeps an offline entry for the server until it is removed in its admin console. Logged
as `tailscale event="forget"` and `event="leaving"`. The sign-in link itself is never logged:
whoever follows it joins the server to their tailnet, and the log needs no password.

Not done: making the server an exit node or subnet router for the tailnet (MicroLink supports
both); only the server itself is reachable over Tailscale.

## Editing channels

The "On the air" card edits the channel tree while the server runs. Click a channel's name to
rename it (Enter keeps it, Esc gives up), the bin icon on a channel under Lobby deletes it, and
**Add channel** adds one under Lobby, up to eight. Each asks first, saying what it does to
stations: a station's buttons hold channel paths, so a renamed or deleted channel leaves a
button pointing at a path that is gone until the station is set again; renaming Lobby changes
every path under it. The server's own channel and Lobby can be renamed but not deleted. The
server's own channel shows on the card always, as it is the server's name. Under their names
the two cards say what they are, "Server root channel" and "Lobby", where the others show
their path.

The change reaches everyone at once, as on a desktop Mumble server: the core
(`srv_channel_add`, `_rename`, `_remove`; `test_server`, against the stations' client) sends a
ChannelState to every client, or for a deleted channel first moves its users to Lobby (a move
each, which they see and the log records) and then sends ChannelRemove. Desktop Mumble and the
stations update their lists live. Names follow the configuration's rules (present, under 32
bytes, no '/', under Lobby unique and not Lobby's own; the server's name may repeat one), and
a refused change says why on the card.

Each channel under Lobby keeps a fixed id, its slot in the configuration (channel *n* is id
*n* + 1; the server's own is 0, Lobby 1), so deleting one renumbers nothing: the PA system's
choices and clients' views stay put, and a new channel takes the first free slot. The web
handler writes the same change into both the running and the saved configuration (the
`chans` namespace in NVS), so it survives a restart without asking for one; the PA system's
saved paths are written again after a rename or delete. The log has `channel event="added"
path=...`, `event="renamed" from=... to=...` and `event="removed" path=...`. A desktop client's
LAN server list shows the server's new name only after a restart (mDNS is advertised at boot);
discovery replies carry it at once.

## Access tokens

A channel under Lobby can be locked with an **access token**: its card on "On the air" has an
*Access token* field (Enter or leaving the field sets it, Esc gives up, empty opens the channel,
each confirmed), and a lock icon beside the name while one is set. Only a client that presents
the token may enter the channel, or hear it from Lobby when *Lobby hears all channels* is on.
The server's own channel and Lobby are always open. Setting a token moves anyone in the channel
who lacks it to Lobby, as a move everyone sees. The PA system belongs to the server and plays
any channel, locked or not.

These are Mumble's own access tokens, so desktop Mumble needs nothing new: its *Server > Access
Tokens* list is sent when connecting and again whenever it changes, and the server takes the
latest list; one that no longer holds the token of the channel the client is in moves it to
Lobby. Tokens are matched exactly, case included, are up to 31 bytes, and cannot contain a
comma (lists of them are written with commas). Stations send theirs from their *Access
tokens* setting (Audio configuration, or the `access_tokens` column of `stations.csv`): in the
first Authenticate, and again, alone, whenever the list is saved, so a change needs no
reconnect; an empty list clears them.

The core (`srv_channel_set_token`; `test_server`, against the stations' client) keeps each
client's tokens as 32-bit FNV-1a hashes, sixteen at most, as many as a station keeps (64 bytes
a user, not 512: the XIAO keeps 44 users in internal RAM; a client's tokens past the sixteenth
are ignored), and checks a hash against the channel's on every move and on
every frame Lobby would hear. A refused move is a PermissionDenied for Enter, which desktop
Mumble shows and a station reports as its button being refused; PermissionQuery tells desktop clients which channels they may enter, so they grey
out the rest. The web handler saves a token into both configurations, like a rename (NVS
`chans`, keys `t1`..`t8`; `ch1_token`..`ch8_token` in `server.csv`), and a deleted or new
channel starts open. The log records `channel event="locked" path=...` and `event="opened"
path=...`, never the token. `/api/status` says only whether a channel is locked; the tokens
themselves come from `POST /api/secrets`, behind the admin password (see "The admin password"),
so a locked page neither shows nor holds them.

This keeps people out of channels they were not given, not people determined to get in: tokens
cross the network only inside TLS to Mumble clients, but to the page over plain HTTP on the LAN
once it is unlocked. There are still
no user identities (no certificates), so anyone can connect under any name.

## The PA system

On the P4-ETH the page has a **PA system** card: a list of every channel to tick and a volume
slider. The speaker on the board's SPK connector plays what someone in any ticked channel would
hear - its own talkers, and with "Lobby hears all channels" on, Lobby plays every channel under
it. Any number of channels at once; with none ticked it is silent. A change applies at once,
the volume when the slider is let go, and both are kept across restarts. The XIAO has no
speaker and shows no card.

**Broadcast to every channel**, a switch on the same card, makes the PA an announcement: what is
said in a ticked channel, by someone in it, also goes to every user in every channel, stations
and desktop clients alike, whatever channel they are in and whatever access token it needs (it is
pushed to them, not entered). Voice a ticked channel only hears from elsewhere - Lobby hearing the
channels under it - is not broadcast, so ticking Lobby broadcasts Lobby's own talkers, not every
channel to every other. A self-deafened client hears none of it. It is off until switched on, and
kept with the rest of the card. A station plays whatever voice the server sends it, so it needs no
change for this; its talker line names whoever is speaking.

The card's state is not a setting in the settings table: those apply only after Save and a
restart, and this applies at once. It has its own NVS namespace, `pa`: `channels`, the ticked
channels' paths joined by newlines, `volume` (0-100; 70 until one is saved,
`SPEAKER_VOLUME`) and `all`, broadcast (0 or 1; off when absent). Paths rather than channel numbers, so that after the channels are renamed or
removed the saved list matches by name and a missing channel is dropped (the log says so when
none is left). `make server-flash-config` does not write it, and erasing the `nvs` partition
clears it.

The core does the choosing (`srv_set_monitor`, a bit per channel, and `srv_set_broadcast`;
`test_server`): the ticked
channels are a listener that is not a user, and every frame they would hear is handed once,
decrypted, to the board's glue under the core's lock. `speaker.c` copies each frame into a
queue and returns; its own task (core 1, above the voice task) decodes and mixes with the
stations' receive path, compiled from their sources (`components/audio/audio_pipeline.c` with
libopus: a 40 ms jitter margin, loss concealment, up to three talkers at once, a fourth
dropped), at a station's 24 kHz, and writes each 20 ms to the codec, whose DMA paces it. The
amplifier is on only while a channel is ticked, and the decoders start afresh each time it
comes on. The volume is the codec's own (`esp_codec_dev_set_out_vol`), changed between frames
without touching the stream. The log has `speaker event="ready"` at boot (or `"failed"` with
the reason, and then no card), then `pa event="restored"` with what was saved, and
`pa event="on" channels="Lobby/Red,Lobby/Blue"` / `"off"` / `event="volume"` /
`event="broadcast" broadcast="on"` for each change.

Not yet heard on the bench: the pins and the codec's settings come from the schematic and
Espressif's ES8311 driver (`esp_codec_dev`), and the level through a real speaker is unknown.

## The admin password

Anyone who reaches the page - on the LAN, the setup network or the tailnet - can change the
server until an **admin password** is set (Server card, *Admin password*; `server.csv` column
`admin_password`, NVS `server`/`admin_pw`). It applies as soon as it is saved, without a restart,
and does two things.

**The page.** With a password set, every change needs it: saving settings, the WiFi scan, adding,
renaming, removing or locking a channel, the PA system, a new certificate, a restart. Looking
needs nothing - the status, who is on, the log and the settings stay visible - but the secrets
are not shown: the channels' access tokens and Tailscale's sign-in link are in no GET
(`/api/status` carries only whether a channel is locked and whether Tailscale wants a sign-in;
`/api/config` never carries passwords or tokens). They come from `POST /api/secrets`, behind the
password, and the page asks again only when `secretsGen` in the status changes.

The header shows a password box. Unlock checks it (`POST /api/unlock`) and the page keeps it for
that browser tab only (`sessionStorage`), sending it with every change as HTTP Basic
authorization (any user name); until then the controls that change something are greyed, the
settings form is disabled and the token fields are gone. Lock forgets it, and the tokens with it.
The server is what refuses: every POST without the right password is answered 401, a wrong one a
second late (one guess a second at most) and logged with where it came from (`web
event="refused" reason="wrong password" from="..."`); an unlock is logged as `web
event="unlocked"`. The settings log shows a password change as `***` and a removal as empty.

**Mumble.** A client that connects with the admin password as its server password (desktop
Mumble's *Password* in the server's entry), under any user name, is marked **admin**; a wrong or
missing password still joins, unmarked. The mark grants nothing yet: the "On the air" card tags
the user *admin*, `/api/status` reports `admin`, and the core's join line says so. A new or
removed password takes the mark from everyone at once (`srv_set_admin_password`); they get it
again by reconnecting with the new one. The core compares the password in constant time and
keeps only the mark. `test_server` covers it.

**While firmware upload is open, the page needs no password** - the ten minutes after a power-on
or RESET (see "Opening firmware upload"), the same proof that someone is at the server. That is
how a forgotten password is replaced: reset the server and change or remove it within ten
minutes. The header says so while it lasts. It is also why `make server-ota` needs no password:
upload only ever happens inside that window. (Mumble's admin mark still needs the password.)

The password crosses the LAN in the clear to the page (plain HTTP, Base64 in a header) but inside
TLS to Mumble clients; over the tailnet both are encrypted by WireGuard. It is kept in NVS as
written, like the WiFi password. It keeps casual and accidental changes out, not someone who can
watch the LAN.

## Opening firmware upload

Server images are not signed, so there is no key to keep; what stops a stranger on the network
(or the tailnet) replacing the firmware is that **upload opens only for someone at the
server**. Both boards:

- **For ten minutes after a power-on or a hand reset**: unplug the server and plug it back
  in, or press its RESET button, or reset it over its
  USB connection - opening the P4-ETH's serial port does that (`make server-p4-log`), and so
  does a reset over JTAG. Counted from boot, so a slow network shortens it.
- **Never after a restart the server made itself**: Restart now on the page, a firmware
  update, the rollback after five minutes without a network - nor after a crash, a watchdog or
  a brownout, so nothing that can be reached or provoked over the network opens it.
- **On the XIAO, also for ten minutes after holding its button for 3 s** (above). The P4-ETH has
  no button it can read.

One upload closes it; outside it `POST /ota` is refused (403) with a message saying how to open
it, and the refusal is logged. At boot the log says which it was: `ota event="open"` with the
cause and the seconds, or `ota event="closed"` with the reset that started it. The page's
Firmware card shows the minutes left, or how to open it.

## Using a desktop Mumble client

Any Mumble 1.4 or later connects: server address, port 64738, any user name; accept the
self-signed certificate. Mumble for iOS and Android connect too (verified on the P4-ETH), once
the server's certificate is one made since 2026-12-16 (see "TLS" under Decisions). For the P4-ETH
from outside the layout's network, the address is its tailnet address, from a machine signed in
to the tailnet. On macOS, Mumble needs the Local Network permission (System Settings >
Privacy & Security > Local Network); an unsigned build cannot hold it and fails with "host
unreachable" for every machine on the LAN - give it an ad-hoc signature
(`codesign --force --deep --sign - /Applications/Mumble.app`) and allow it when asked.

## Bringing it up

```
cp server.example.csv server.csv   # fill in the WiFi network
make server-build
make server-flash            # hardware access
make server-flash-config     # hardware access: writes only the nvs partition
                             # LED dark afterwards? press RESET on the XIAO
make server-log              # hardware access: 20 s of serial, no reset
make server-load HOST=<ip>   # how many clients, and what each costs
make server-voice-load HOST=<ip>   # how many can talk at once, cleanly
make server-ota HOST=<ip>    # hardware access: a new build over WiFi, after a power-on or holding the button 3 s
```

Then open `http://<ip>/`: the server's address is on the page header, and in the router's
client list as `ntrak-server`. Without WiFi settings, join `ntrak-server-XXXX` and open
`http://192.168.4.1/` instead. A short press on the server's button blinks the last number of
its address.

The P4-ETH, on Ethernet:

```
make server-p4-build
make server-p4-flash             # hardware access
make server-p4-flash-config      # hardware access: the same server.csv, its WiFi and light left out
make server-p4-log               # hardware access: resets the board (its USB-serial chip does)
make server-p4-ota HOST=<ip>     # hardware access: a LAN or tailnet address, within 10 min of a power-on or RESET
```

Its address is in the router's client list as `ntrak-server`. Open its page and sign it in to
Tailscale from the link at the top of the Tailscale card, or put an auth key in `server.csv` (`ts_key`)
before `server-p4-flash-config`.
