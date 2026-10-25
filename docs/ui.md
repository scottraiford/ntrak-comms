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
SPLASH (5 s)  ── WiFi connection starts here, in the background
   │  touched ─────────────────────────────────────▶ CONFIG
   │ timeout
   ▼
no configuration set? ──yes─────────────────────────▶ CONFIG
   │ no
   ▼
WiFi up yet? ──no (failed) ─────────────────────────▶ CONFIG
   │ yes
   ▼
PTT ──two-finger swipe──────────────────────────────▶ CONFIG
```

WiFi association begins when the splash begins, so the decision at the 5 s timeout is "is it
up", not "start trying". "No configuration set" means an empty WiFi SSID in NVS.

## 3. Splash

A scaled-down render of the Orlando NTrak logo:
`https://orlandontrak.com/wp-content/uploads/2023/07/Orlando-NTrak-Logo-New.png`

Over **5 seconds**, color is added to the image in lines rising from the bottom. The refresh
interval must be granular enough that the animation reads as smooth.

Any touch during the splash opens the configuration UI.

## 4. PTT screen

Four colored **buttons**. "Square" is approximate - once a channel is joined they all have
different dimensions. Each carries a short text label; a label wider than its button wraps
**naively by character**, not on word boundaries.

Buttons are **press-and-hold**. Transmissions are short; holding for the duration is expected.
A station **hears only the channel it has joined**.

- **First press on a button whose channel is not joined: join only.** The station joins that
  channel, and the button **grows with an animation to about 1.5x its size**, pushing and
  squeezing the other three aside. The user usually reuses the last channel; the grown button
  makes that the easy target while the other three stay reachable.
- If the finger is **still down when the grow animation completes**, transmission begins.
- **Any press on the joined (grown) button transmits** for as long as it is held.
- **Two-finger swipe** opens the configuration UI.

Label text, Mumble channel name and color for each button come from the configuration UI.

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

Options for each of the **four** buttons. Per button: the **color** (chosen from a palette of
**at least 8**), the **label**, and the **Mumble channel name**.

### Audio configuration

The **station name**; the Mumble **server address, port and certificate**; **bitrate** and any
other parameter the Mumble client exposes.

### Keyboard

One component, consistent across every view that takes text.

## 6. Persistence

**NVS.** The key/value store in the 24 KB `nvs` partition; keys ≤ 15 characters. `station` is
the only component that reads or writes it - every other component receives its values at init
(`docs/architecture.md`).

Working data model, to be firmed up when `station` is written:

| Namespace | Key | Type | Notes |
|---|---|---|---|
| `wifi` | `ssid`, `psk` | str | empty `ssid` = "no configuration set" |
| `station` | `name` | str | root pane; Mumble username |
| `station` | `host`, `port`, `cert_fp` | str, u16, str | Audio configuration pane |
| `ch0`..`ch3` | `label`, `channel`, `color` | str, str, u8 | `color` indexes the palette |
| `audio` | `bitrate`, `complexity`, `sidetone_db`, `volume` | u32, u8, i8, u8 | |

The 2 MB `storage` partition is not needed by this spec and stays unused for now.

## 7. Implementation notes

### Toolkit: LVGL on `esp_lcd`

Scrollable lists, a consistent keyboard, a three-button top bar and a palette picker are
LVGL's core widgets (`lv_list`, `lv_keyboard`, `lv_btn`, `lv_textarea`). Two specifics:

- LVGL's label wrap breaks on spaces. **Character wrap is done by `station`**: measure the label
  at the chosen font, insert line breaks at the last character that fits.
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

"About 1.5x size" needs a definition, because the two readings give very different layouts in a
2x2 grid on 320x240 (base cells 160x120):

| Reading | Joined button | Diagonal button | Diagonal in mm |
|---|---|---|---|
| 1.5x **linear** (240x180) | 240x180 | **80x60** | 10 x 7.5 - below the fingertip minimum |
| 1.5x **area** (~1.22x linear) | 192x144 | 128x96 | 16 x 12 - comfortable |

**Recommended: 1.5x area.** It is the natural LVGL implementation too: two flex rows in a flex
column, animate the joined button's `flex_grow` from 1 to 1.5 and its row's from 1 to 1.5, and
the layout reflows every frame with no hand-written geometry. Every button stays ≥ 96 px in
both dimensions.

### The config list gets ~100 px

Top bar ~40 px, then the halves. 100 px at this density is **two** 44 px rows; lists will
scroll constantly. Options: ~36 px rows, or let the split favor the list on panes whose
information is sparse. `lv_keyboard` wants roughly the bottom 60% of the screen, so keyboard
panes drop the halves and show only the top bar and the text being edited.

### Splash rendering

- **Scale offline, not on the device.** Fit the logo inside 320x240 preserving aspect, centre it
  on the dark background, convert to an RGB565 `const` array in flash (~100-150 KB of DROM, no
  RAM). The logo URL is a build input; fetching and converting it is a script in the repo.
- **The reveal is cheap.** Rows below the wipe line draw in color, rows above in grayscale
  computed on the fly from the same RGB565 pixel. Only the band between the previous and current
  wipe line is redrawn each frame - a strip of 1-3 rows regardless of frame rate. **48 Hz moves
  the line exactly one row per frame** over 5 s; 30 Hz at 1.6 rows per frame is also smooth. No
  framebuffer in RAM is needed.

### Still unspecified

- **The PTT screen while disconnected.** Per `docs/architecture.md`, a dropped server must leave
  a responsive screen that says so - not a bounce to the config UI, which the boot flow does
  only for the *initial* failure. The buttons should show a reconnecting state and refuse
  presses until `READY`.
- **Information content of the non-root panes.** Only the root pane's is specified.
- **After Save.** Saving the WiFi pane should trigger a reconnect attempt and, on success, land
  on the PTT screen rather than back in the tree.
- **Headset detection.** With press-and-hold PTT the mic is only live while a button is held,
  so the hook-switch-as-mute rationale for the mic-line DC sense (`docs/hardware.md`) is gone.
  Its remaining use is a "no headset plugged in" indicator. Optional.

### Button palette

Eight colors that stay distinct at ~100 px and against each other, label text in black or white
chosen per color by luminance. `#FAD97A` is deliberately excluded - a button in the chrome color
would look like part of the frame.

| | | | |
|---|---|---|---|
| red `#D64545` | orange `#E8842C` | green `#3FA34D` | teal `#2AA198` |
| blue `#3B82C4` | purple `#8E5BB5` | pink `#D86FA1` | grey `#8A8F98` |
