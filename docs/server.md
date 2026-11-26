# The server

A Mumble server for the six stations, running on a **Seeed XIAO ESP32-C6** as a WiFi client on
the layout's network. It is a second firmware in this repository (`server/`), built and flashed
through the `server-*` Makefile targets. It serves the stations first: desktop Mumble clients
must be able to connect, join and talk, but features only they would use are left out.

## The board

Read from the bench unit with esptool: **ESP32-C6FH4** (QFN32, revision v0.1), one RISC-V core
at 160 MHz, 512 KB of SRAM and no PSRAM (the C6 has none), **4 MB of flash** in the package,
40 MHz crystal, the USB-C connector on the chip's USB Serial/JTAG.

The RF path runs through an antenna switch the firmware drives: GPIO3 low powers it and GPIO14
selects the antenna, low for the ceramic one on the board and high for the U.FL connector
(Seeed's board file in espressif/arduino-esp32, `variants/XIAO_ESP32C6`). `server/main/board.h`
holds the choice. The user LED is GPIO15.

## Decisions

- **TLS.** 1.2 only, one cipher suite (ECDHE-ECDSA-AES128-GCM-SHA256), P-256 only. The key is
  ECDSA P-256, made on the device at first boot with a self-signed certificate and kept in NVS
  (namespace `tls`); its SHA-256 is what stations pin. No client certificates are requested,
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
- **Addressing.** DHCP. Discovery (a broadcast Mumble ping the server answers, or mDNS) is for
  later.
- **Administration.** The web server is always on, port 80, no password (the server is a
  low-value device on a trusted network). Configuration, live status and signed OTA with
  rollback, with the server's own signing key (`make server-ota-key`, gitignored: back it up).
- **WiFi power save is off.** Every voice packet crosses the air twice.

## Milestones

0. **The memory measurement.** WiFi, the web server and a TLS listener that holds connections
   open and echoes what it receives. `make server-load HOST=<ip>` opens clients one at a time,
   reads the heap from `/api/heap` after each, holds them all with a message every 5 s, then
   closes them and checks the heap returns to where it started.
1. Shared protocol pieces (protobuf, varint, OCB2-AES, message ids) split out of
   `components/mumble`; the server core, platform-free, running on the Mac against the
   stations' CLI and a desktop client. See "Milestone 1" below.
2. The C6 port: the real stations connect.
3. Configuration page, status, OTA, a setup access point when WiFi cannot join.
4. Syslog, NTP, deployment notes.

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
  answered "everyone may"; channel edits and kicks are refused. Voice is validated, stamped with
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
  loopback, refused channel edits, the list ping, the timeout. `make server-itest` runs the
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
- **The LED** (`status_led.c`) breathes slowly while all is well, glows steadily while someone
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

**Open: a transient when many users leave at once.** With 44 users leaving 50 ms apart the
lowest free heap fell to 58 KB, ~100 KB below the 44-user level (still above the admission
reserve; nothing failed). Each departure sends a UserRemove to everyone left - ~950 tiny TLS
records in two seconds - and with `TCP_NODELAY` each is a segment lwIP holds until it is
acknowledged. The cost grows with the square of the user count (~15 KB at 15 users). The
likely remedy is to coalesce each connection's writes per loop pass into one record.

## Bringing it up

```
make server-ota-key          # once; back up server/server_signing_key.pem
cp server.example.csv server.csv   # fill in the WiFi network
make server-build
make server-flash            # hardware access
make server-flash-config     # hardware access: writes only the nvs partition
                             # LED dark afterwards? press RESET on the XIAO
make server-log              # hardware access: 20 s of serial, no reset
make server-load HOST=<ip>   # milestone 0
```
