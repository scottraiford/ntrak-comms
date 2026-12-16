# ntrak-comms

Wired intercom stations for a model railroad layout: six M5Stack CoreS3 SE units, each with a
Module Audio stacked on the M-Bus, powered over USB-C, driving a TRRS headset or a rewired POTS
handset, talking to a Mumble server on the LAN - and that server's own firmware, for a Seeed
XIAO ESP32-C6 on WiFi or a Waveshare ESP32-P4-ETH on Ethernet with Tailscale.

## Status

The station firmware is verified everywhere a Mac can verify it, and one station has been on
the bench (2026-10-26: it boots, touch, the WiFi scan and the keyboard work, audio works both
ways); the rest of its hardware checklist is in `docs/hardware.md`. The server runs on both its
boards, serving stations and desktop Mumble (and, verified on the P4-ETH, Mumble for iOS and
Android). What exists:

- A from-scratch Mumble client (TLS control channel, OCB2-AES128 UDP voice, legacy framing
  for umurmur through Mumble 1.5), libopus 1.6.1 fixed-point at 24 kHz, a per-talker jitter
  buffer and mixer with sidetone, and the station state machine with press-and-hold PTT on four
  touchscreen buttons that join a channel first and transmit once the server confirms.
- The screens (LVGL 9.6): a logo splash whose status line says what is wrong, the PTT grid with
  the 2x grow animation, and a configuration tree (WiFi scan, channels from the server's own
  list, audio and server settings, remote configuration) reached by a two-finger swipe - and the
  same settings on a web page served by the station, generated from one shared schema.
- Over-the-air updates with rollback (below), per-station provisioning as an NVS image,
  SNTP (DHCP's server, then a configured one) for the clock on the configuration screen, syslog
  of every connection, join, PTT and configuration event as `key="value"` lines over UDP, and the
  whole station as a macOS app for demos and testing.
- The server (`server/`, `docs/server.md`): channels (edited live, each optionally locked with an
  access token that clients present), voice relay over UDP or the TLS tunnel,
  discovery, an always-on page with settings, live status, a log and firmware upload (opened
  only by someone at the server), syslog, and on the P4-ETH Tailscale, voice encryption on
  the chip's AES engine and a PA system: a speaker that plays the channels picked on the page.
- About 3,000 host checks across fifteen test programs, two host stations relaying real voice
  through the development server, a voice load test for the server, and a headless tour of
  every screen. The board support layer is a transcription of M5's sources, still being checked
  on the bench (`docs/hardware.md`).

## Quickstart

```sh
make setup      # prints the ESP-IDF install steps (does not run them)
make doctor     # checks toolchain, ESP-IDF, serial port
make build
```

To flash: long-press **RESET** for ~3 s until the green LED lights, release, then:

```sh
make flash
```

Per-station settings (WiFi, server, name, channels) are a row of `stations.csv` (copy
`stations.example.csv`): `make provision STATION=n` then `make flash-config STATION=n` writes
just the NVS partition. `make help` lists everything, including the host builds and tests.

## Run it on the Mac

```sh
make mac-run
```

Builds `build-host/NTrak Comms.app` and opens it: the real screens, the real Mumble client and
the real codec on the Mac's microphone and speakers (use headphones - sidetone feeds back through
speakers). Right-click or a two-finger trackpad swipe is the two-finger swipe, and the Mac's
keyboard types into any open text field (Enter = OK, Esc = Back). Configuration is
a row of `stations.csv` in the repo if present, else `~/.ntrak-comms/stations.csv`; the Audio
pane's Save writes it. `Enable remote configuration` serves the station's page at
`http://localhost:8080/` (`--port N` for another; a second copy of the app cannot share it). Needs SDL2 and OpenSSL from Homebrew (and ESP-IDF's cJSON).

## Design record

- [docs/architecture.md](docs/architecture.md) - components, tasks, control/data plane split,
  session state machine.
- [docs/hardware.md](docs/hardware.md) - board and module choice, the analog front end, pin
  budget, per-station BOM.
- [docs/protocol.md](docs/protocol.md) - the Mumble client, Opus settings, resource budget,
  voice targets.
- [docs/ui.md](docs/ui.md) - the screens: splash, PTT, configuration tree, keyboard; NVS.
- [docs/deployment.md](docs/deployment.md) - bringing the stations into service.
- [docs/server.md](docs/server.md) - the server firmware: both boards, its page, upload,
  Tailscale, voice capacity, bringing it up.

## Configuring and updating a station over WiFi

On the station, `Configuration > Enable remote configuration` restarts it into a boot with no
audio and no Mumble, just WiFi and a page, and the splash shows `Remote config - http://<ip>/`.
That page, styled after the club site, offers every setting the touch screen does - WiFi (with
a scan), the four buttons, server and audio - plus a firmware upload and the station's status.
Saves are written at once; WiFi changes and everything else apply when you press **Restart into
normal operation** (or `Disable remote configuration` on the touch screen).

Upload `build/ntrak-comms.bin` from the page, or run

```bash
make ota HOST=<ip>
```

The station checks the image, restarts into it, and rolls back to the previous
one if the new build cannot reach the server within five minutes.

