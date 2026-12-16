# Deployment

How to bring a new station into service, from the configuration of the first bench station
(read from its remote-configuration page, 2026-10-26). The per-station settings live in
`stations.csv` (gitignored: it holds the WiFi password); `make provision STATION=n` turns a row
into `build-host/nvs-n.bin`.

## The six stations

| Station | Name | Differs from the others in |
|---|---|---|
| 1 | Demo 1 | - (the bench unit) |
| 2 | Demo 2 | name only |
| 3 | Demo 3 | name only |
| 4 | Demo 4 | name only |
| 5 | Demo 5 | name only |
| 6 | Demo 6 | name only |

Shared by all six, as the bench station has them:

| Setting | Value |
|---|---|
| WiFi | `N-Trak` (password in `stations.csv`) |
| Server | empty: the station finds the server on the network (docs/server.md, "Discovery"); no certificate pin |
| Buttons | `Button 1`-`4` on `Lobby/Red`, `Lobby/Green`, `Lobby/Blue`, `Lobby/Purple`; colours red, green, blue, pink |
| Audio | 32 kbps, Initial volume 75%, sidetone Medium (-12 dB), PTT mode Latching, echo canceller On, mic gate Off |
| System | NTP `pool.ntp.org` (DHCP's server first), time zone `EST5EDT,M3.2.0,M11.1.0`, syslog off |

Rename a station by editing its `name` cell (it is the Mumble user name, so each must be
unique on the server); everything else can be changed per row the same way.

## Per station

1. **Module Audio PIN SWITCH at B** (underneath the module). At A the codec's two clocks are
   reversed and there is no audio in either direction. Seat the module on the CoreS3 SE.
2. **Firmware.** Connect USB-C. A new unit: hold RESET about 3 s until the green LED lights,
   release, then `make flash`. A unit already running this firmware needs no button.
3. **Configuration.** `make flash-config STATION=n`. It rebuilds the station's image from
   `stations.csv` and writes the whole NVS partition, so it replaces anything set on the
   touchscreen.
4. **Check.** The splash shows the logo in colour, the station connects (`make log` shows WiFi,
   `voice over UDP` and the station's name), and the PTT screen shows four buttons and the
   volume bar at 75%. Plug a headset into the TRRS **HEADPHONE** jack, tap a button to join,
   tap it again to talk: you hear yourself faintly, a desktop Mumble client in the same channel
   hears you. Tap again to stop.

After the first USB flash, updates go over WiFi: `Configuration > Enable remote configuration`,
then upload `build/ntrak-comms.bin` on the station's page or `make ota HOST=<ip>`. Images are
not signed. A station still running an older, signed build rejects unsigned uploads: flash it
over USB once.

## Worth deciding before the layout opens

- **Certificate pinning.** The bench station accepts any certificate. Pinning the server's
  (the server shows it on its page, with a Copy button) stops another machine on the LAN posing
  as the server, and makes discovery accept only that server; put it in the `cert_fp` column.
  Make the server's certificate final first: one made before 2026-12-16 stops iPhones
  connecting, and the page's **Make a new certificate** replaces it with a new fingerprint
  (`docs/server.md`, "TLS"). Pins of the old one then fail until updated.
- **Access tokens.** A channel locked on the server's page admits only stations holding its
  token. List each station's tokens in the `access_tokens` column, comma-separated and quoted
  (`"yard,east end"`), or add them on the station under Audio configuration, Access tokens.
- **Button labels.** `Button 1`-`4` are the firmware defaults; labels such as `Dispatch` or
  `Yard` go in the `b<N>_label` columns.
- **Syslog.** Off. `syslog_to` = `server` sends every connection, join and transmission to the
  server the station uses, which shows them in its page's Log card (and forwards them to its own
  syslog host if it has one); `address` sends them to `syslog_host`:`syslog_port` instead.
