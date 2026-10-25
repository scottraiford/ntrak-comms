# ntrak-comms

Wired intercom stations for a model railroad layout: six M5Stack CoreS3 units, each with a
Module Audio stacked on the M-Bus, driving a TRRS headset or a rewired POTS handset, talking
to a Mumble server on the LAN.

## Status

Scaffold. The firmware is an empty idle loop - no hardware has been on the bench yet.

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

`make help` lists everything.

## Run it on the Mac

```sh
make mac-run
```

Builds `build-host/NTrak Comms.app` and opens it: the real screens, the real Mumble client and
the real codec on the Mac's microphone and speakers (use headphones - sidetone feeds back through
speakers). Right-click or a two-finger trackpad swipe is the two-finger swipe, and the Mac's
keyboard types into any open text field (Enter = OK, Esc = Back). Configuration is
a row of `stations.csv` in the repo if present, else `~/.ntrak-comms/stations.csv`; the Audio
pane's Save writes it. Needs SDL2 and OpenSSL from Homebrew.

## Design record

- [docs/architecture.md](docs/architecture.md) - components, tasks, control/data plane split,
  session state machine.
- [docs/hardware.md](docs/hardware.md) - board and module choice, the analog front end, pin
  budget, per-station BOM.
- [docs/protocol.md](docs/protocol.md) - the Mumble client, Opus settings, resource budget,
  voice targets.
- [docs/ui.md](docs/ui.md) - the screens: splash, PTT, configuration tree, keyboard; NVS.

## Updating a station over WiFi

Images are signed: run `make ota-key` once and keep the key (it is gitignored). On the station,
`Configuration > Enable update` restarts it into update mode - no audio, no Mumble, just WiFi
and a page - and the splash shows `Update mode - http://<ip>/ota`. Open that address in a
browser and upload `build/ntrak-comms.bin`, or run

```bash
make ota HOST=<ip>
```

The station verifies the signature, restarts into the new image, and rolls back to the previous
one if the new build cannot reach the server within five minutes. `Disable update` on the
configuration pane restarts it normally without updating.

