# Hardware

Design record for one station. Nothing here has been verified against physical hardware.

## What a station is

| | |
|---|---|
| Controller | M5Stack **CoreS3 SE** (or CoreS3) - ESP32-S3, 16 MB flash, 8 MB quad PSRAM |
| Audio | M5Stack **Module Audio** (ES8388 codec, TRRS jack with auto CTIA/OMTP switching) |
| Transducer | Wired TRRS headset, **or** a POTS handset rewired to CTIA |
| Controls | Touchscreen only - no physical button (decided 2026-10-25) |
| Network | WiFi, 2.4 GHz |

**CoreS3 SE over CoreS3:** same S3, same flash/PSRAM, same AXP2101, same onboard audio, same
touchscreen. It drops the camera, IMU, magnetometer, proximity sensor and battery, none of which
a wall-powered intercom needs.

## Why this and not the alternatives

- **ESP32-S3, not ESP32 or C3/C6.** The S3's vector extensions matter for Opus; the C-series is
  single-core at 160 MHz. The classic ESP32 was briefly the pick when a Bluetooth headset was on
  the table (BT Classic exists only there - the S3 is BLE-only), but the design went all-wired,
  which removed the constraint along with the WiFi/BT coexistence risk and ~60 ms of latency.
- **Wired only, and close-coupled transducers.** A headset or a handset held to the ear means
  **no acoustic echo cancellation**. AEC was the single most expensive thing in the budget, in
  both CPU and schedule. Keeping it out is the reason the CPU numbers in `docs/protocol.md` work.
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
| AW9523B (0x58) | P0_1 M-Bus 5 V, P0_2 speaker amp enable, P0_5 USB OTG, P1_1 **LCD reset**, P1_7 boost enable (first). TOUCH_INT on P1_2 → G21. M5 writes no direction registers. |
| LCD | ILI9342C on SPI2: SCLK G36, MOSI G37, CS G3, DC G35 (M5GFX multiplexes it with MISO; we never read), 40 MHz, BGR, inverted. Init list in the file. |
| Touch | FT6336U at 0x38, FT5x06 register map, 320x240. No reset line anywhere. |
| Onboard audio | ES7210 (0x40) and AW88298 (0x36) on I2S1: MCLK G0, BCK G34, WS G33, DIN G14, DOUT G13. |
| **Module Audio I2S** | **One mapping, no A/B register exists in M5's library:** BCK **G0**, MCLK **G7**, WS **G6**, DOUT **G13**, DIN **G14**. |
| ES8388 (0x10) | Full init list transcribed; ratio code 0x04 at 24 kHz with MCLK = 256 x fs; 16-bit I2S. |
| Module helper STM32 (0x33) | 0x00 TRS mic jack, **0x11 headset mic - resets to CLOSED at power-up**, 0x10 CTIA/OMTP (manual only), 0x20 jack inserted (RO). |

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
4. **M-Bus 5 V.** Measure M-Bus pin 28 after boot. 0 V means the AW9523B needs its direction
   registers (0x04/0x05) written, which M5's library never does.
5. **Module helper.** "Module Audio helper not answering" means no 5 V, or the module is not
   seated. Answering means the STM32's headset-mic switch (0x11) is open.
6. **Display.** Splash visible? Blank: backlight DLDO1 (measure), LCD_RST on P1_1. Mirrored or
   rotated: `esp_lcd_panel_mirror`/`swap_xy` in `bsp_display_init`. Wrong colours: BGR / invert.
7. **Touch.** A tap on the splash opens configuration. Nothing: the FT5x06 read at 400 kHz.
8. **Sidetone, before any network.** Speak into the headset; hear yourself. This proves both
   I2S directions, the ES8388 and the jack routing at once. Silent: 0x11, mic gain
   (`MIC_GAIN_STEPS`), or the input - try LIN2/RIN2 (0x0A = 0x10, 0x0B = 0x80). Noise or
   garbage: the ES7210 is still driving G14 - confirm ALDO2 is off, or write ES7210 0x00 = 0xFF.
9. **Network.** With `make flash-config`, the log shows WiFi, TLS, sync, "voice over UDP".
10. **Two-way.** A desktop Mumble client in the channel: hear it; press a button; be heard.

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
shouting. Mix the mic path back into the earpiece at -12 to -18 dB, in the codec's analog bypass
or in the audio task. This is distinct from crosstalk, which is unwanted: a 4-pole jack shares
one ground between headphone return and mic return, and a sloppy path couples far-end audio into
transmit at ~-30 dB, which makes **the far end hear its own echo**. Target better than -40 dB.

A rewired handset earpiece is typically a 150-300 Ω dynamic element rather than a 32 Ω driver,
so it reads quieter at the same drive. That is a per-device-type gain preset, selected from the
hook-switch-vs-button signature.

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
