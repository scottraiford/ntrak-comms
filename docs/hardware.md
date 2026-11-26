# Hardware

Design record for one station. Nothing here has been verified against physical hardware.

## What a station is

| | |
|---|---|
| Controller | M5Stack **CoreS3 SE** (or CoreS3) - ESP32-S3, 16 MB flash, 8 MB quad PSRAM |
| Audio | M5Stack **Module Audio** (ES8388 codec, TRRS jack with auto CTIA/OMTP switching) |
| Transducer | Wired TRRS headset, **or** a POTS handset rewired to CTIA |
| Controls | Touchscreen only - no physical button (decided 2026-10-25) |
| Power | **USB-C, 5 V** (decided 2026-10-25); the SE has no battery |
| Network | WiFi, 2.4 GHz |

**CoreS3 SE over CoreS3** (checked against M5's CoreS3-SE page and M5Unified/M5GFX sources,
2026-10-25): same ESP32-S3, 16 MB flash, 8 MB quad PSRAM, AXP2101 + AW9523B power path, BM8563
RTC, ILI9342-family 320x240 panel with FT6336U touch, AW88298 speaker amp **and the ES7210
dual-mic ADC** (so the ALDO2 hand-off below still applies). It drops the camera (GC0308),
proximity sensor (LTR-553), IMU (BMI270), magnetometer (BMM150), the DIN base and **the
battery** - none of which a wall-powered intercom needs. USB-C is the S3's native USB ("USB OTG,
USB Serial/JTAG" in the spec), which backs the console setting in `sdkconfig.defaults`. The
M-Bus exposes G0/1/2/5/6/7/8/9/10/11/12/13/14/17/18/35/36/37/43/44 - identical to the CoreS3
for everything this project uses; the camera GPIOs simply go nowhere. M5Unified treats the two
boards as one case everywhere except the sensors. M5 lists the Module Audio as compatible with
the SE.

**No battery means the AXP2101 runs from USB-C alone.** Whether a station powers up on its own
when 5 V is applied (the AXP2101 lists VBUS insertion as a power-on source; M5's EFUSE
configuration of it is not documented) is on the bring-up checklist - a wall unit must come
back after a power cut without anyone pressing its button.

## Why this and not the alternatives

- **ESP32-S3, not ESP32 or C3/C6.** The S3's vector extensions matter for Opus; the C-series is
  single-core at 160 MHz. The classic ESP32 was briefly the pick when a Bluetooth headset was on
  the table (BT Classic exists only there - the S3 is BLE-only), but the design went all-wired,
  which removed the constraint along with the WiFi/BT coexistence risk and ~60 ms of latency.
- **Wired only, and close-coupled transducers.** A headset or a handset held to the ear means
  no *room* echo canceller - the kind that models 100+ ms of reflections and would have been the
  single most expensive thing in the budget. What a handset does leak, its earpiece into its own
  mic a few centimetres away, is a path of a few milliseconds behind a fixed delay, and a short
  canceller of 5 ms handles it for a few percent of a core (`docs/protocol.md`, "Echo").
- **CoreS3 + module over a bare devkit + codec board.** A DevKitC-1 plus the Module Audio costs
  roughly $38/station against ~$65, but needs per-unit wiring and a fully printed enclosure.
  At six units the module stacking directly on the M-Bus wins on assembly labour and finish.
- **Module Audio is not optional.** CoreS3 has a mic and a speaker already, but no TRRS jack and
  no mic bias. The ES8388 is what makes a headset work.
- **No built-in capacitive touch.** The S3's touch peripheral is unreliable (the `touch_sens`
  driver is non-functional, counter overflow hangs the hardware, and Espressif's own FAQ
  recommends an external touch IC where interference matters). A real momentary button also
  survives being hit by someone walking past.

## Bring-up, as transcribed from M5's sources

`components/bsp/bsp_cores3.c` is a transcription of M5Unified (`Power_Class.inl`,
`M5Unified.inl`), M5GFX (`M5GFX.cpp`, `Panel_ILI9342.hpp`) and M5Module-Audio (`es8388.cpp`,
`M5Module_Audio.cpp`), fetched 2026-10-25. **It has never run.** What the sources establish:

| | |
|---|---|
| Internal I2C | SDA G12, SCL G11, port 1. PMIC/expander at 100 kHz, touch at 400 kHz. |
| AXP2101 (0x34) | id register 0x03 = 0x4A. ALDO1 1.8 V (AW88298), ALDO2 3.3 V (ES7210), ALDO3 (camera), ALDO4 (TF). **Backlight is DLDO1** (0x90 bit 7, 0x99 = 20..28). |
| AW9523B (0x58) | P0_0 **touch reset (held high)**, P0_1 M-Bus 5 V, P0_2 speaker amp enable, P0_5 USB OTG, P1_0 camera reset, P1_1 **LCD reset**, P1_7 boost enable (first). TOUCH_INT on P1_2 → G21. **M5GFX's autodetect configures it**: CONFIG_P0 = 0x18, CONFIG_P1 = 0x0C (TOUCH_INT, AW_INT inputs), GCR 0x11 = 0x10 (port 0 push-pull), LEDMODE 0x12/0x13 = 0xFF (GPIO mode). `expander_init` transcribes that; an earlier note here claiming M5 writes no direction registers was wrong. |
| LCD | ILI9342**C or E** on SPI2: SCLK G36, MOSI G37, CS G3, DC G35 (M5GFX multiplexes it with MISO; we never read), 40 MHz, BGR, inverted. M5GFX: the family shipped first with the C and later with the E, whose command set differs and which must not get the C's list. Both lists are in the file; `CONFIG_NTRAK_LCD_ILI9342E` picks (default C). M5GFX detects by read-back through D9h, which needs the D/C-as-MISO trick esp_lcd lacks. |
| Touch | FT6336U at 0x38, FT5x06 register map, 320x240. No reset line anywhere. |
| Onboard audio | ES7210 (0x40) and AW88298 (0x36) on I2S1: MCLK G0, BCK G34, WS G33, DIN G14, DOUT G13. |
| **Module Audio I2S** | **PIN SWITCH at B on every station** (decided 2026-10-26): bit clock **G0**, MCLK **G7**, WS **G6**, DOUT **G13**, DIN **G14** - the library's ESP32-S3 branch. The switch exchanges bus pins 22 and 24. The first unit arrived at **A**: there the clocks are reversed, every ADC sample read exactly zero and nothing played until the firmware matched (bench). A module left at A needs `PIN_I2S_BCK`/`MCLK` exchanged; check the switch before fitting a module. |
| ES8388 (0x10) | Full init list transcribed; **ratio code 0x02** (MCLK/256: the I2S driver makes MCLK = 256 x fs; the library's 0x04 for 24 kHz assumes a fixed 12.288 MHz MCLK); 16-bit I2S. |
| Module helper STM32 (0x33) | 0x00 TRS mic jack (persisted in the helper's flash), 0x10 CTIA = 0 / OMTP = 1 (persisted), **0x11 headset mic - resets to CLOSED at power-up**, 0x20 jack inserted (RO), 0x30/0x40 RGB LEDs, 0xFE firmware version, 0xE0 UID. **Caveat:** the published helper firmware source (hex dated 2025-02) handles only 0x00/0x10/0x30; the library that uses 0x11 is newer. `bsp_init` logs 0xFE and reads 0x11 back; a module that ignores the write needs its helper firmware updated (M5Module-Audio-Internal-FW, IAP over I2C) before the headset mic can work. |

**The I2S conflict, resolved on paper:** the ES7210 has its own rail, ALDO2. `bsp_init` leaves
ALDO2 off (writes 0x90 = 0xBD where M5 writes 0xBF), so the onboard ADC is unpowered and cannot
drive G14 while the module's ES8388 does. The AW88298 only listens on G13 and is held with
I2SEN = 0. G0 carrying BCK is a strapping pin; M5's own library does the same.

**Do not turn the built-in speaker into a speakerphone.** Open-air speaker plus mic brings AEC
straight back - the thing this whole design exists to avoid.

## Bring-up checklist

In this order; each step resolves an `UNVERIFIED` in `bsp_cores3.c`. Stop at the first failure.

1. **Console.** `make flash`, `make log`. Boot banner visible? If silent, switch
   `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG` to `CONFIG_ESP_CONSOLE_USB_CDC` in `sdkconfig.defaults`.
2. **Heap.** The `internal heap free` line after all four starts is the real memory budget;
   compare with `docs/protocol.md`. Also `uxTaskGetStackHighWaterMark` on `audio` after a few
   minutes of two-way audio (32 KB stack, 23.5 KB measured scratch).
3. **PMIC.** `bsp` logs the AXP2101 id; "expected 0x4A" means I2C pins or pull-ups.
4. **M-Bus 5 V.** Measure M-Bus pin 28 after boot. 0 V: the expander configuration
   (`expander_init`, from M5GFX) or the precharge; compare register 0x02 bit 1.
5. **Module helper.** "Module Audio helper not answering" means no 5 V, or the module is not
   seated. The log line shows the helper's firmware version and whether 0x11 read back open;
   "NOT open" means the helper firmware predates the headset-mic register - update it.
   Confirm the module's PIN SWITCH is at **B** (the first unit arrived at A).
6. **Display.** Splash visible? Blank, washed out or wrongly toned with the backlight on: the
   unit may carry the ILI9342E - set `CONFIG_NTRAK_LCD_ILI9342E=y` and rebuild. Blank with no
   backlight: DLDO1 (measure), LCD_RST on P1_1. Mirrored or rotated:
   `esp_lcd_panel_mirror`/`swap_xy` in `bsp_display_init`. Wrong colours: BGR / invert.
7. **Touch.** A tap on the splash opens configuration. Nothing: the FT5x06 read at 400 kHz.
8. **Sidetone, before any network.** Speak into the headset; hear yourself. This proves both
   I2S directions, the ES8388 and the jack routing at once. Silent: 0x11, mic gain
   (`MIC_GAIN_STEPS`), or the input - try LIN2/RIN2 (0x0A = 0x10, 0x0B = 0x80). Noise or
   garbage: the ES7210 is still driving G14 - confirm ALDO2 is off, or write ES7210 0x00 = 0xFF.
9. **Network.** With `make flash-config`, the log shows WiFi, TLS, sync, "voice over UDP".
10. **Two-way.** A desktop Mumble client in the channel: hear it; press a button; be heard.
11. **Power cut.** Unplug USB-C, plug it back: the station must boot without a button press.
    If it does not, the AXP2101's VBUS power-on needs enabling in `pmic_init` (and check what
    a 6 s power-button hold does to a unit nobody can reach).

## Analog front end

Every endpoint presents as **CTIA**: electret mic on the sleeve, stereo headphone on tip/ring1,
ground on ring2. Handsets are rewired to match, so there is exactly one electrical profile.

**Headset presence comes from the module, not from custom wiring.** The Module Audio's STM32G030
performs TRRS insertion detection and exposes it over I2C (0x33). An earlier draft designed a
mic-line DC tap (100k + 100nF into Port B G8) to decode the CTIA inline-button resistances and a
handset hook switch wired as a 0 Ω short; it is **not built**. With press-and-hold PTT on the
touchscreen the mic is only live while a button is held, so the hook-switch-as-mute rationale
is gone, and insertion detect covers the only remaining need. The circuit and threshold table
are in git history (`4f3f6c1`) if a handset ever needs to signal more than presence.

**Sidetone is mandatory, not optional.** A handset with no sidetone feels dead and users start
shouting. The audio task mixes the raw mic into the earpiece at the Audio pane's sidetone
level (default -12 dB; -60 = off), never through a decoder - **and only while transmitting**,
ramped over ~11 ms at each edge so it never clicks: hearing yourself is the sign you are on
the air (decided 2026-10-25). This is distinct from crosstalk, which is unwanted: a 4-pole jack shares
one ground between headphone return and mic return, and a sloppy path couples far-end audio into
transmit at ~-30 dB, which makes **the far end hear its own echo**. Target better than -40 dB.

A rewired handset earpiece is typically a 150-300 Ω dynamic element rather than a 32 Ω driver,
so it reads quieter at the same drive. The Initial volume setting and the PTT screen's volume drag cover it.

## Per-station BOM

| | ~$ |
|---|---|
| M5Stack CoreS3 SE | 40 |
| M5Stack Module Audio | 18 |
| USB-C supply | 3 |
| Printed wall cradle | 2 |
| **Total** | **~63** |

Headset or handset is separate: $8-25 for a stock TRRS headset, $5-20 for a handset depending on
whether it is surplus or new. Six stations land near $380 plus transducers.

## References

- [M5Stack CoreS3](https://docs.m5stack.com/en/core/CoreS3)
- [M5Stack Module Audio](https://docs.m5stack.com/en/module/Module-Audio) /
  [driver source](https://github.com/m5stack/M5Module-Audio)
- [ESP32-S3 errata](https://docs.espressif.com/projects/esp-chip-errata/en/latest/esp32s3/03-errata-description/index.html),
  [ESP-FAQ on touch](https://docs.espressif.com/projects/esp-faq/en/latest/software-framework/peripherals/touch.html)
- [TI TS3A227E](https://www.ti.com/product/TS3A227E) - the proper way to decode headset buttons,
  rejected here as a QFN-only part not worth a PCBA run at six units.
