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
   stations' CLI and a desktop client.
2. The C6 port: the real stations connect.
3. Configuration page, status, OTA, a setup access point when WiFi cannot join.
4. Syslog, NTP, deployment notes.

## Bringing it up

```
make server-ota-key          # once; back up server/server_signing_key.pem
cp server.example.csv server.csv   # fill in the WiFi network
make server-build
make server-flash            # hardware access
make server-flash-config     # hardware access: writes only the nvs partition
make server-log              # hardware access: 20 s of serial
make server-load HOST=<ip>   # milestone 0
```
