# UI

The screen design, as specified by Scott on 2026-10-25 and refined the same day. Sections 1-6
are the spec; section 7 is the implementation notes that fall out of it. No UI code exists yet.

**All control interface is the touchscreen.** There is no physical button.

Hardware: 2.0" IPS, **320x240**, RGB565, ~200 PPI (1 mm ≈ 8 px, a comfortable fingertip target
is ~70 px). FT6336U capacitive touch, 2 points. See `docs/hardware.md`.

## 1. Theme

- Light: **`#FAD97A`**.
- Dark: **`#1F4D2E`** (dark green; accepted as a proposal, may be altered later).
- Whatever other colors are needed to make the interface look good. The button palette in §7 is
  accepted for now.
- One keyboard component, used identically everywhere a string is entered.

## 2. Boot flow

```
power on
   │
   ▼
SPLASH "Booting"  ── WiFi connection starts here, in the background
   │  touched ─────────────────────────────────────▶ CONFIG
   │ 5 s timeout
   ▼
no configuration set? ──yes─────────────────────────▶ CONFIG
   │ no
   ▼
WiFi up yet? ──no (failed) ─────────────────────────▶ CONFIG
   │ yes
   ▼
PTT ──two-finger swipe──────────────────────────────▶ CONFIG
   │ disconnect, or any other error
   ▼
SPLASH "Reconnecting" ──touched─────────────────────▶ CONFIG
   │ READY again
   ▼
PTT
```

WiFi association begins when the splash begins, so the decision at the 5 s timeout is "is it
up", not "start trying". "No configuration set" means an empty WiFi SSID in NVS - or an empty
Server setting with no certificate pinned while several servers answer discovery
(`docs/server.md`, "Discovery"): the station connects to none of them, and configuration opens
at the Server pane with the servers listed.

**The splash is the screen for every state that is not READY.** A disconnect or any other
error after boot returns to it, with the status line saying why; it returns to PTT when the
station is READY again. It never bounces to the configuration UI on its own - that happens only
for the initial boot failure. A touch on the splash opens the configuration UI at any time,
including while reconnecting, which is how a bad WiFi setting gets fixed.

## 3. Splash

A scaled-down render of the Orlando NTrak logo, `assets/orlando-ntrak-logo.png` (fetched
2026-10-25 from `https://orlandontrak.com/wp-content/uploads/2023/07/Orlando-NTrak-Logo-New.png`).
3600x2400 RGBA, 38% opaque - the rest is transparent and composites onto the dark background.
Its palette is four colors: yellow-orange **`#FFBA20`**, red **`#FF0000`**, black, white. The
theme's `#FAD97A` is a paler relative of that yellow.

The logo is **reduced in size** to leave room for a **status line at the bottom**: "Booting",
"Reconnecting", or another informative line. One layout serves boot and every later not-READY
state; only the text changes.

Over **5 seconds**, color is added to the image in lines rising from the bottom. The refresh
interval must be granular enough that the animation reads as smooth.

Any touch on the splash opens the configuration UI.

## 4. PTT screen

Four colored **buttons**. "Square" is approximate - once a channel is joined they all have
different dimensions. Each carries a short text label; a label wider than its button wraps
**naively by character**, not on word boundaries.

Buttons are **press-and-hold**. Transmissions are short; holding for the duration is expected.
A station **hears only the channel it has joined**.

- **First press on a button whose channel is not joined: join only.** The station joins that
  channel, and the button **grows with an animation to about 2x its area**, pushing and
  squeezing the other three aside. The user usually reuses the last channel; the grown button
  makes that the easy target while the other three stay reachable.
- If the finger is **still down when the grow animation completes**, transmission begins.
- **Any press on the joined (grown) button transmits** for as long as it is held.
- **PTT mode** (decided 2026-10-26; Audio configuration, *PTT mode*): **Latching, the default** -
  the first tap on a button whose channel is not joined joins it; a tap on the joined button
  starts transmitting and the next tap stops it; a tap on another button while transmitting
  stops and joins that channel. **Momentary** keeps the press-and-hold behaviour above:
  transmit while held, starting when the grow animation completes if the first press is held.
  The thick pale border on the joined button shows transmission in both modes.
- **The Module Audio's three LEDs** light in the transmitting button's colour while transmitting,
  and are off otherwise (decided 2026-10-26). *LED brightness* (System configuration, 0-100 %,
  default 100) sets them; 0 turns them off.
- **Two-finger swipe** opens the configuration UI.
- **One-finger vertical swipe, anywhere on the screen**, sets the earpiece volume (decided
  2026-10-26): up is louder. A bar on the right edge shows the volume at all times, under a
  speaker icon in the top-right corner whose arcs grow out from the speaker with the level -
  none and a mute cross at zero, then one, two, three arcs, three at 100%. The drag is not
  saved: every boot starts at the **Initial volume** setting (Audio configuration, default 75%),
  and saving a new Initial volume does not change the current volume until the next boot.

Label text, Mumble channel name and color for each button come from the configuration UI.

## 5. Configuration UI

A tree of one-finger-scrollable menu lists, each displayed as a **pane**.

Every pane has the same frame: a top bar with **Back** on the left, the pane **title** in the
middle, **Save** on the right. The remaining space is split horizontally - the **top half shows
information**, the **bottom half holds the scrollable list**.

**Save** commits the pane's changes and returns to the parent pane. Configuration usually
involves several changes at once, so saving never leaves the tree. Changes take effect on Save:
a WiFi change reconnects in the background while configuration continues, and the information
areas reflect it as it happens. **Back** returns to the parent pane. Leaving the tree from the
root lands on PTT if the station is READY, otherwise on the splash.

### Root pane

List: `WiFi configuration`, `Channel configuration`, `Audio configuration`.
Information: whether WiFi is connected, the station's IP address, the station's name.

### WiFi configuration

List: `Scan`, `Custom SSID`, `Password`.
Information: the current **SSID** and the station's **IP address**, at least.

- **Scan** scans for networks and lists them, with a lock icon on any that require a password.
  Selecting a secured network opens the password pane.
- **Custom SSID** opens the keyboard to enter an SSID.
- **Password** opens the keyboard to enter the password. **The password is not hidden during
  entry.**

### Channel configuration

Options for each of the **four** buttons. Per button: the **color** (chosen from a palette of
**at least 8**), the **label**, and the **Mumble channel**, picked from the list of channels the
server reports (refreshed live as the server adds or removes them), with "Custom name..." as the
typed fallback for when the station is not connected.

Channels are stored as **paths through the server's tree**: `Lobby/Red`, with `/` alone
for the root channel. Mumble's reference server forbids `/` in channel names, so a path is
unambiguous; a bare name such as `Red` still resolves to the first channel of that name
anywhere in the tree, so a flat server works without paths. Up to 16 channels are listed.

### Audio configuration

The **station name**; the Mumble **server address, port and certificate**; the **access tokens**; **bitrate** (the pane's
information area shows the server's limit when it caps the configured value); **initial volume**
(the earpiece volume at boot; the PTT screen's drag changes it live and is not saved);
**sidetone** (Off / Low -18 dB / Medium -12 dB / High -6 dB, chosen from a list); and any other
parameter the Mumble client exposes.

**Server** opens its own pane, which saves the address, port and certificate together:

- The **servers found** on the network, each with its name, address and users. Picking one pins
  its certificate and takes its port, with no address stored, so the station follows that server
  across DHCP changes and ignores any other. The list is whatever the last discovery found -
  the station's own before connecting, or a scan.
- **Scan** (**Scan again** once there is a list) looks for servers. It takes about 1.5 s, during
  which the station handles nothing else: voice pauses if it is connected.
- **Custom address** opens the keyboard for an address; a pinned certificate stays pinned.
- **Find automatically** clears the address and the pin: the station connects to whichever
  server answers, as long as only one does.

Information: the address (or "found on the network"), what is pinned (by name when the last
discovery saw it), how many servers were found, and the station's status.

**Access tokens** (specified 2026-12-16) opens a pane whose information area lists the configured
tokens and whose list offers **Add** and **Delete**. **Add** opens the keyboard for a new token,
which joins the list. **Delete** opens a list of the tokens; tapping one removes it. The pane's
Save sends the list to the station; Back drops the changes.

Tokens are Mumble's access tokens: codes a server's locked channels ask for. The station sends
them when it connects and again whenever they are saved, without reconnecting; the server then
admits it to, and lets it hear, the channels whose codes it holds. At most 16, each 1-31
characters with no comma (the keyboard refuses one) and no space at either end; the same code
twice is kept once, and Add disappears from a full list. The station's syslog records how many
tokens were saved, never the codes.

### Mic gate configuration

**Mic gate** (Off / On) silences the transmitted mic between words; the talker's own voice in the
earpiece is not gated. **Opens at** (the mic level, -70 to -20 dBFS; it closes 3 dB under),
**Attack**, **Hold** and **Release** are set with a **slider**: the pane shows the value with its
unit, the setting's help and its range, and has `-` / `+` buttons that step a hundredth of the range
(at least 1) for an exact value. Save puts the value back in the Mic gate pane, whose Save commits
it, as a typed value does. The web page shows the same four as range inputs with their values.
Information: whether the gate is on, its level and its three times.

### Keyboard

One component, consistent across every view that takes text.

## 6. Persistence

**NVS.** The key/value store in the 24 KB `nvs` partition; keys ≤ 15 characters. `station` is
the only component that reads or writes it - every other component receives its values at init
(`docs/architecture.md`).

The data model (`station_nvs.c`):

| Namespace | Key | Type | Notes |
|---|---|---|---|
| `wifi` | `ssid`, `psk` | str | empty `ssid` = "no configuration set" |
| `station` | `name` | str | root pane; Mumble username |
| `station` | `host`, `port`, `cert_fp` | str, u16, str | Audio configuration pane |
| `station` | `tokens` | str | the access tokens, comma-joined: at most 16 codes of 1-31 bytes; empty = none |
| `ch0`..`ch3` | `label`, `channel`, `color` | str, str (path, ≤63), u8 | `color` indexes the palette |
| `audio` | `bitrate`, `init_vol`, `sidetone_db`, `ptt_mode`, `aec` | u32, u8, i8, u8, u8 | init_vol: the volume at boot, 0..100 (the PTT drag is never stored); sidetone: -60 = off, never above 0; ptt_mode: 0 latching (default), 1 momentary; aec: the echo canceller, 1 on (default), 0 off |
| `audio` | `gate`, `gate_lvl`, `gate_att`, `gate_hold`, `gate_rel` | u8, i8, u16, u16, u16 | the mic gate: 0 off (default), 1 on; opens at -70..-20 dBFS (-40); attack 1..50 ms (2), hold 0..2000 ms (300), release 10..2000 ms (150) |
| `system` | `ntp`, `tz`, `syslog_to`, `syslog`, `syslog_port` | str, str, u8, str, u16 | SNTP fallback server, POSIX TZ; syslog_to: 0 off, 1 the server (port 514), 2 the `syslog` host and port - absent, as before it existed, it is 2 when `syslog` is set and 0 otherwise |
| `station` | `update` | u8 | set by `Enable remote configuration`; the next boot serves the page, and leaving the mode clears it |
| `station` | `chans` | blob | the server's channel paths as last seen, '\n'-joined, for the page and the touch list in that mode |

Provisioning: `make provision STATION=n` builds this layout as an NVS image from a row of
`stations.csv` (`tools/provision.py`, `stations.example.csv`), and `make flash-config` writes
just that partition. Six stations differ in one or two cells; the rest is shared.

The 2 MB `storage` partition is not needed by this spec and stays unused for now.

## 7. Implementation notes

### What exists (2026-10-25)

`components/ui/` implements §1-6 on **LVGL 9.6** (pinned `^9.2` in `idf_component.yml`; one
`lv_conf.h` serves the device and the host). The screens include no ESP-IDF header and run on
the Mac as `make ui-sim` (an SDL window driven by a fake station; `c` two-finger swipe, `d` drop
the server, `x` deny the next join; with a text field open, keys type into it). **`make ui-shots` is how the screens are reviewed**: a
headless scripted tour of every screen and transition writes `build-host/shots/*.png`.

Measured on that tour: **LVGL heap peak ~32.5 KB** against the 48 KB device pool, which lives
in PSRAM. The draw buffers are **two 5-line stripes** (6.4 KB, internal DMA memory): LVGL renders
one while the other is sent. Single-buffered, a full-screen repaint took ~35 ms (the grow
animation nearer 25 fps than 30); the SPI bus alone needs 30.7 ms at 40 MHz, so double buffering
is worth ~4 ms a frame and nothing beyond that is - the panel's clock is the limit. Not yet
measured on the device. Internal RAM, not draw speed, is the constraint. The grow animation is `flex_grow` 100 → 241 on the joined button and its row (the
property is a `uint8_t`, so the 2.41 ratio becomes integers). The naive character wrap is
visible in the tour: a squeezed "Dispatch" renders as "Dispatc / h", as specified.

**Any touch on the splash means any touch.** The splash's handler is on the screen object, and
LVGL does not bubble a press from a clickable child, so the logo images and the wipe container are
made non-clickable; a press on the logo opens configuration like one on the background (tour:
`config-from-splash-logo-tap`, a real SDL mouse event on the logo). The two-finger swipe opens
configuration from the splash as well as from the PTT screen, so the Mac's right-click works there.

**Failures say why.** The snapshot carries a short `reason` (48 bytes) set by whoever saw the
failure: the device glue maps the WiFi driver's disconnect code to words ("wrong password",
"network not found", "signal lost", "password too short" for a config the driver rejects),
and the bridge maps the client's error to "server unreachable", "server certificate
mismatch", "server stopped answering" or the server's own Reject text. The splash status line
becomes "WiFi failed - wrong password" / "Reconnecting - server unreachable", the root pane's
WiFi line and the WiFi pane's Status line show the WiFi reason, and the root pane's Status
line shows the server reason once WiFi is up. A successful WiFi or server connection clears it.

**A desktop keyboard works on the host.** `ui_key(code)` feeds a printable code point, Backspace,
Enter or Esc to the open text field through the same `lv_textarea` the on-screen keys use, so the
numeric filter and length limit apply unchanged; Enter is OK and Esc is Back. The simulator routes
its SDL keypad device there before its hotkeys, the Mac app queues SDL text-input and editing keys
from its event watch. The device has no caller, so the linker drops the function: the firmware
image is byte-identical with or without it.

**Remote configuration** (`docs/architecture.md`, "Remote configuration and OTA"): the root
pane's fourth entry is `Enable remote configuration`, which restarts the station into a boot with
no audio and no Mumble that serves the configuration page; the splash then reads
`Remote config - http://<ip>/`, the root pane shows `Configure at http://<ip>/` on its own line
(the URL must not wrap; the station name gives way to it), and the entry reads `Disable remote
configuration`. The Audio pane shows the running firmware version. Both are in the tour
(`splash-update`, `config-root-update`).

**Choice fields** (`STATION_KIND_CHOICE`, e.g. PTT mode) list their options from the schema on a
generic pane (`PANE_CHOICE`) and as a select on the web page.

**The panes render from the schema.** `contracts/station_schema.c` lists every field with its
label, group, kind and limits; the root list is the schema's groups, the Channel pane shows the
per-button fields, and every other group (Audio, System) is a generic pane of its fields, each
field's kind choosing its editor (keyboard, channel list, palette, sidetone presets). A new group
in the schema is a new root entry and pane. The WiFi pane keeps its hand-made Scan / Custom SSID /
Password flow. The web page
builds its form from the same table over `/api/schema`.

**Volume on the PTT screen.** A 30 px strip on the right holds the speaker icon (drawn, not a
font glyph: a cone and body, then chords tracing concentric arcs - `lv_draw_arc` wrapping through
0 degrees rendered broken at this size) and a 10 px bar. The grid of buttons takes the remaining
290 px. Arcs: 1-33% one, 34-66% two, 67-100% three; 0 a red cross. A one-finger press is held back
until it is classified (`gesture_classify_press`, unit-tested): still for 120 ms is a button press;
24 px of mostly vertical movement first is a volume drag (200 px spans the full range) and no
button is pressed; mostly sideways is nothing; a lift before either is a tap, sent as a press and a
release. So a volume swipe starting on a button never joins its channel or opens the mic, at the
cost of a press starting up to 120 ms later - on the device on top of the gesture filter's 80 ms
wait for a second finger. Once a press is decided, sliding off the button keeps it pressed (LVGL's
press lock, on by default) until the finger lifts. The UI keeps its own copy of the volume and sends
`STATION_CMD_SET_VOLUME` as it changes; the core applies it live (`set_volume` op) and never
saves it. At boot the core applies `config.initial_volume`; a saved change to that setting is
stored and applied at the next boot, never to the running volume. The tour drags from a button, the gap and the strip (`ptt-volume-*`) and checks that no
drag pressed a button and that a still press still does.

**The root pane shows the clock** (`Clock: Mon Oct 26 01:02`, local time to the minute, refreshed
by the status tick; `not set` until SNTP has run) above the memory line; the information area
grew to 112 px so a wrapped status, the clock and the memory line all fit. The System pane's
information area shows the clock, the syslog destination and the firmware version. **Syslog to**
is a choice - Off, The server, Address - and the Syslog host and port items are listed only with
Address; with The server the information area names the server's address, or "once found".

**The root pane shows memory**: "Memory: 203 KB + 7.7 MB PSRAM free" - free internal heap and
free PSRAM, stamped by the device glue at every publish (`heap_caps_get_free_size`) and refreshed
by a `STATION_EVT_STATUS` the station task emits every 5 s, so the figure moves while you watch
it. On the Mac the line is the process's resident size. This is the "real heap number on first
boot" the budget in `docs/protocol.md` is waiting for, readable without a serial cable.

Not yet run on hardware: the device port (`ui_port_esp.c`: esp_lcd flush with the
transfer-done callback, FT6336U polling through the gesture filter, the UI task) sits on
`bsp_display_init` and `bsp_touch_read`, which are now real code - the ILI9342C panel on SPI2
through `esp_lcd_ili9341` with M5GFX's init list, the AW9523B-driven reset, and the FT5x06
touch driver - but transcribed from M5's sources and never executed. `ui_start` logs and
returns the bsp's error if the panel fails to come up, and the rest of the station carries on
without a screen. Panel orientation, color order and the touch read are on the bring-up
checklist in `docs/hardware.md`.


### Toolkit: LVGL on `esp_lcd`

Scrollable lists, a consistent keyboard, a three-button top bar and a palette picker are
LVGL's core widgets (a flex-column list of buttons, `lv_keyboard`, `lv_button`, `lv_textarea`).
Two specifics:

- LVGL's label wrap breaks on spaces. **Character wrap is done in `ui_ptt.c`**: measure the
  label at the chosen font and insert line breaks at the last character (UTF-8 aware) that fits.
- LVGL's pointer input is **single-point**. The two-finger swipe detector runs on raw FT6336U
  reads beside LVGL and gates what LVGL sees. It is not an LVGL gesture.

### The join gates the transmit - a correctness rule, not a UX one

"Transmit when the grow animation completes" has a network round trip hiding inside it. The
join is a `UserState` sent to the server, and the station is **not in the new channel until the
server's `UserState` comes back**. Audio sent before that lands in the *previous* channel.

So transmission begins at **the later of**: the animation completing, and the server confirming
the join - and only if the finger is still down. On a LAN the confirmation (~50-150 ms) usually
beats a ~400 ms animation, so the user never notices; the rule exists for the time it does not.
If the server answers `PermissionDenied`, the button animates back to its base size and shows
the error. `docs/protocol.md` has the sequence.

### Geometry under growth

Growth is **about 2x area**. The implementation is LVGL's flex layout: two flex rows in a flex
column; animate the joined button's `flex_grow` and its row's from 1 to *g*, and the layout
reflows every frame with no hand-written geometry. In a 2x2 grid on 320x240 (base cells
160x120), one *g* on both axes gives:

| `flex_grow` *g* | Area | Joined button | Diagonal button | Diagonal in mm |
|---|---|---|---|---|
| 2.41 (= 1 + √2) | **2.0x** | 226x170 | 94x70 | 12 x 9 - at the fingertip minimum |
| 2.0 | 1.78x | 213x160 | 107x80 | 13 x 10 - a little roomier |

Start at *g* = 2.41 for the specified 2x; drop toward 2.0 if the diagonal button feels cramped
on hardware. The diagonal button's label gets one short line either way.

### The config list gets ~100 px

Top bar ~40 px, then the halves. 100 px at this density is **two** 44 px rows; lists will
scroll constantly. Options: ~36 px rows, or let the split favor the list on panes whose
information is sparse. `lv_keyboard` wants roughly the bottom 60% of the screen, so keyboard
panes drop the halves and show only the top bar and the text being edited.

### Splash rendering

- **Scale offline, not on the device.** Fit the logo inside 320x240 preserving aspect, centre it
  on the dark background, convert to an RGB565 `const` array in flash (252x168, 85 KB of DROM,
  no RAM). `make logo` regenerates `splash_logo.bin` from `assets/` with `tools/logo2bin.py`.
- **The reveal is cheap.** Rows below the wipe line draw in color, rows above in grayscale
  computed on the fly from the same RGB565 pixel. Only the band between the previous and current
  wipe line is redrawn each frame - a strip of 1-3 rows regardless of frame rate. **48 Hz moves
  the line exactly one row per frame** over 5 s; 30 Hz at 1.6 rows per frame is also smooth. No
  framebuffer in RAM is needed.

### Headset presence

The Module Audio's onboard STM32G030 performs TRRS insertion detection and reports it over I2C
(address 0x33, register 0x20; `docs/hardware.md` has the register map and the helper-firmware
caveat). That is the presence check. **No custom
wiring**: the mic-line DC tap in earlier drafts is not built. Presence only drives a "no
headset" indicator; press-and-hold PTT already gates the mic.

### Decided by implementation

- **The color wipe plays once, at boot.** Later returns to the splash show the logo already
  colored with only the status line changing; five seconds of animation per reconnect attempt
  would fight the backoff timer.
- **Back drops the pane's unsaved edits.** Save is the commit; it sends the changed fields and
  `SAVE_CONFIG` in one burst.
- **Presses show.** Back and Save invert (dark face, light text, a light border) while the finger
  is down, and take touches a few pixels beyond their edges; a list row turns lighter with a bar at
  its left; a palette swatch gains a border. LVGL's default pressed state (35% darker) did not
  show on the panel.
- **Save redraws before it sends.** The parent pane is drawn first, then the fields and
  `SAVE_CONFIG` go to the station. The station task runs above the UI on the same core, and a
  save that reconnects (a TLS handshake) or searches for the server holds that core for seconds;
  until it finishes the screen does not change and touches wait.
- **Information area contents.** Root: WiFi (with the failure reason), station name, status
  (with the server reason), free memory - or, in update mode, the upload address and firmware
  version. WiFi: SSID, status, IP. Audio: server, name, bitrate (and the server's limit when it
  applies), firmware version. Server: address, pin, servers found, status. Channel: the button's
  label and channel path.
- **The splash's status line scrolls** when it is wider than the screen, as "Not configured -
  3 servers found - choose one" is.

### Button palette

Eight colors that stay distinct at ~100 px and against each other, label text in black or white
chosen per color by luminance. `#FAD97A` is deliberately excluded - a button in the chrome color
would look like part of the frame.

| | | | |
|---|---|---|---|
| red `#D64545` | orange `#E8842C` | green `#3FA34D` | teal `#2AA198` |
| blue `#3B82C4` | purple `#8E5BB5` | pink `#D86FA1` | grey `#8A8F98` |
