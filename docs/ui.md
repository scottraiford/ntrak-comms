# UI

The screen design, as specified by Scott on 2026-10-25. Sections 1-6 are the spec; section 7
is the implementation notes and open questions that fall out of it. No UI code exists yet.

Hardware: 2.0" IPS, **320x240**, RGB565, ~200 PPI (1 mm ≈ 8 px, a comfortable fingertip target
is ~70 px). FT6336U capacitive touch, 2 points. See `docs/hardware.md`.

## 1. Theme

- Light: **`#FAD97A`**.
- Dark: a **dark green** (exact value to be chosen - see §7).
- Whatever other colors are needed to make the interface look good.
- One keyboard component, used identically everywhere a string is entered.

## 2. Boot flow

```
power on
   │
   ▼
SPLASH (5 s) ──touched──────────────────────────────▶ CONFIG
   │ timeout
   ▼
no configuration set? ──yes─────────────────────────▶ CONFIG
   │ no
   ▼
connect to configured WiFi ──failed─────────────────▶ CONFIG
   │ connected
   ▼
PTT ──two-finger swipe──────────────────────────────▶ CONFIG
```

## 3. Splash

A scaled-down render of the Orlando NTrak logo:
`https://orlandontrak.com/wp-content/uploads/2023/07/Orlando-NTrak-Logo-New.png`

Over **5 seconds**, color is added to the image in lines rising from the bottom. The refresh
interval must be granular enough that the animation reads as smooth.

Any touch during the splash opens the configuration UI.

## 4. PTT screen

Four colored squares, each carrying a short text label. A label wider than its square wraps
**naively by character**, not on word boundaries.

- Press a square: the station transmits Mumble audio on that square's channel.
- Two-finger swipe: opens the configuration UI.

Label text, channel name and color for each square come from the configuration UI.

## 5. Configuration UI

A tree of one-finger-scrollable menu lists, each displayed as a **pane**.

Every pane has the same frame: a top bar with **Back** on the left, the pane **title** in the
middle, **Save** on the right. The remaining space is split horizontally - the **top half shows
information**, the **bottom half holds the scrollable list**.

### Root pane

List: `WiFi configuration`, `Channel configuration`, `Audio configuration`.
Information: whether WiFi is connected, the station's IP address, the station's name.

### WiFi configuration

List: `Scan`, `Custom SSID`, `Password`.

- **Scan** scans for networks and lists them, with a lock icon on any that require a password.
  Selecting a secured network opens the password pane.
- **Custom SSID** opens the keyboard to enter an SSID.
- **Password** opens the keyboard to enter the password. **The password is not hidden during
  entry.**

### Channel configuration

Options for each of the **four** supported Mumble channels. At minimum, per channel: the **UI
color** (the square's color on the PTT screen, chosen from a palette of **at least 8**) and the
**label**. The Mumble channel name is also configured here (§4).

### Audio configuration

The **station name**, plus **bitrate** and any other parameter the Mumble client exposes.

### Keyboard

One component, consistent across every view that takes text.

## 6. Persistence

**NVS.** Decided 2026-10-25. The key/value store in the 24 KB `nvs` partition; keys ≤ 15
characters. `station` is the only component that reads or writes it - every other component
receives its values at init (`docs/architecture.md`).

Working data model, to be firmed up when `station` is written:

| Namespace | Key | Type | Notes |
|---|---|---|---|
| `wifi` | `ssid`, `psk` | str | empty `ssid` = "no configuration set" |
| `station` | `name` | str | shown on root pane; Mumble username |
| `station` | `host`, `port`, `cert_fp` | str, u16, str | **not in the spec's UI - see §7** |
| `ch0`..`ch3` | `label`, `channel`, `color` | str, str, u8 | `color` indexes the palette |
| `audio` | `bitrate`, `complexity`, `sidetone_db`, `volume` | u32, u8, i8, u8 | |

Everything else the firmware needs - the ordered channel list, gain presets - derives from
these. The 2 MB `storage` partition is not needed by this spec and stays unused for now.

## 7. Implications and open questions

What the spec settles, what it changes elsewhere in the design, and what it leaves open. The
first three change other documents and are the ones to read.

### Toolkit: LVGL

Scrollable lists, a consistent keyboard, a three-button top bar and a palette picker are
LVGL's core widgets (`lv_list`, `lv_keyboard`, `lv_btn`, `lv_textarea`), and `lv_keyboard`
in particular is designed for exactly this screen class. Hand-rolling those on M5GFX is weeks of
work that would end up as a worse LVGL. **Decision: LVGL on `esp_lcd`.** This closes the open
question in `docs/architecture.md`. Two LVGL specifics to know:

- LVGL's label wrap breaks on spaces. **Character wrap has to be done by the station**: measure
  the label at the chosen font, insert line breaks at the last character that fits. Cheap, but
  not a flag.
- LVGL's pointer input device is **single-point**. The two-finger swipe detector runs on raw
  FT6336U reads beside LVGL, and gates what LVGL sees (the lift/land suppression in the earlier
  discussion). It is not an LVGL gesture.

### Channel model: four squares means Mumble voice targets, not channel joins

A Mumble client is in **one** channel and transmits to it. Making "press square N" mean "join
channel N, then transmit" costs a `UserState` round trip on every press and means the station
only hears whichever channel it last transmitted to.

Mumble has the right primitive already: **`VoiceTarget`** registers up to 30 targets, each
naming channels, and every voice packet carries a 5-bit target id in its header byte - the
`target` field `docs/protocol.md` already describes. Register four targets at connect; press
square N → transmit with target N. No join, no latency, no state change.

That raises the question the spec does not answer: **which channels does a station hear?**
Options, in order of preference:

1. **Channel listeners** (`UserState.listening_channel_add`, Mumble ≥ 1.4). The station sits in
   a home channel and listens to the other three. Hears all four, transmits to any one. The
   full intercom. Needs a 1.4+ server - verify.
2. Hear only the home channel. Simplest; the other three squares are talk-only.
3. Switch channel on press. The naive model; rejected above.

`docs/protocol.md` is updated: the channel-cycling design is superseded, and `VoiceTarget` plus
listeners join the protocol work.

### Press semantics: hold, or latch?

"If a square is pressed, it will activate transmitting." Read as **press-and-hold** (transmit
while the finger is down, stop on lift) - it is called Push-To-Talk, and latching an open mic on
a wall unit is how six stations end up broadcasting room noise. But a hold means a hand on the
screen for the whole transmission. Confirm.

### Things the spec leaves out

- **The Mumble server address.** Host, port and the pinned certificate fingerprint are not in
  any pane. They have to live somewhere: an entry under Audio configuration, a fourth root item
  (`Server configuration`), or provisioned once and never shown. Pick one.
- **The physical button on Port B (G9).** Its role was channel cycling, which this spec replaces
  with the four squares. Best use now: a tactile PTT for the **last-used square**, so a station
  with a handset in one hand does not need a finger on the glass. The headset's inline button
  (the mic-line DC sense on G8) can do the same. Or drop it.
- **What the PTT screen shows while disconnected.** Per `docs/architecture.md`, a dropped server
  must leave a responsive screen that says so - not a bounce to the config UI, which the boot
  flow does only for the *initial* failure. The squares should show a reconnecting state.
- **Information content of the non-root panes.** Only the root pane's is specified. The WiFi
  pane presumably shows the current SSID and connection state; the channel pane the four
  squares as they will look.
- **After Save.** Saving the WiFi pane should trigger a reconnect attempt and, on success, land
  on the PTT screen rather than back in the tree.

### Timing: start WiFi during the splash

The spec connects to WiFi *after* the 5 s timeout. Starting the connection when the splash
starts hides most of the WiFi association time inside the animation, and the decision at
timeout becomes "is it up yet" rather than "start trying". Nothing visible changes; the PTT
screen appears several seconds sooner. Recommended unless there is a reason for the ordering.

### Geometry

- **Four "squares" on 320x240.** A 2x2 grid filling the screen gives 160x120 rectangles. True
  squares are 120x120, and a 2x2 of those is 240 wide, leaving an **80 px column** - a natural
  home for the station name, connection state and who is talking. Worth considering.
- **The config list gets ~100 px.** Top bar ~40 px, then the halves. 100 px at this density is
  **two** 44 px rows. Lists will scroll constantly. Options: shrink rows to ~36 px, or let the
  split favor the list on panes whose information is sparse.
- **The keyboard.** `lv_keyboard` wants roughly the bottom 60% of a 240 px screen. The pane
  frame (top bar + information) does not fit above it; keyboard panes drop the halves and show
  only the top bar and the text being edited.

### Splash rendering

- **Scale offline, not on the device.** Fit the logo inside 320x240 preserving aspect, centre it
  on the dark background, convert to an RGB565 `const` array in flash (~100-150 KB of DROM, no
  RAM). The logo URL is a build input; fetching and converting it is a script in the repo.
- **The reveal is cheap.** Rows below the wipe line draw in color, rows above in grayscale
  computed on the fly from the same RGB565 pixel (luma from the 5/6/5 fields - a few shifts).
  Only the band between the previous and current wipe line needs redrawing each frame, so the
  per-frame cost is a strip of 1-3 rows regardless of frame rate. **48 Hz moves the line exactly
  one row per frame** over 5 s, which is the natural rate; 30 Hz with 1.6 rows per frame is
  also smooth. No framebuffer in RAM is needed for this.

### Colors

- The dark green needs a value. Proposal: **`#1F4D2E`** (reads as green beside `#FAD97A`
  without going teal; white text passes contrast on it).
- Palette proposal for the squares, eight colors that stay distinct at 120 px and against each
  other, with label text in black or white chosen per color by luminance:

  | | | | |
  |---|---|---|---|
  | red `#D64545` | orange `#E8842C` | green `#3FA34D` | teal `#2AA198` |
  | blue `#3B82C4` | purple `#8E5BB5` | pink `#D86FA1` | grey `#8A8F98` |

  `#FAD97A` is deliberately not in the palette: a square in the chrome color would look like
  part of the frame. Replace freely; the constraint is distinctness, not these values.
