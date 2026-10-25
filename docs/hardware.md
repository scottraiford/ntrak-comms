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

## The I2S conflict

CoreS3 carries its own audio: an **ES7210** dual-mic ADC (I2C 0x40) and an **AW88298** speaker
amp (0x36), on I2S over G0/G13/G14 plus G33/G34. The Module Audio's ES8388 is at 0x10, so **I2C
is clean** - the clash is on I2S.

- **DIN is the problem.** The ES7210 and the ES8388's ADC would both drive that line. Two
  outputs, one net. The ES7210 must be disabled over I2C or held in reset (AW9523B) so only the
  ES8388 talks.
- **DOUT is harmless.** The AW88298 only listens; it would play far-end audio out the built-in
  speaker. Mute it over I2C, or keep it deliberately as an alert channel.
- The Module Audio ships **A/B I2S pin configurations** precisely to dodge host codecs; B is
  documented as matching CoreS3.

**Do not turn the built-in speaker into a speakerphone.** Open-air speaker plus mic brings AEC
straight back - the thing this whole design exists to avoid.

## Analog front end

Every endpoint presents as **CTIA**: electret mic on the sleeve, stereo headphone on tip/ring1,
ground on ring2. Handsets are rewired to match, so there is exactly one electrical profile.

**Mic-line DC sense - now optional.** With press-and-hold PTT on the touchscreen the mic is
only live while a button is held, so the hook-switch-as-mute rationale is gone. What remains is
a "no headset plugged in" indicator for the UI. If built, it is the same tap: a TRRS plug has
four conductors and all four are spoken for, so the mic line's DC level is the only signal a
handset has:

```
mic node ──[100k]──┬── CoreS3 Port B, G8 (ADC1)
                   │
               [100nF]
                   │
                  GND
```

τ = 10 ms: strips the audio AC, leaves the DC. With the module's ~2.2 kΩ bias off 3.3 V MICBIAS:

| Condition | Mic node |
|---|---|
| Electret, no button | ~1.5-2.2 V |
| Button A / 0 Ω short | ~0 V |
| Button B / 150 Ω | ~0.21 V |
| Button C / 250 Ω | ~0.34 V |
| Button D / 500 Ω | ~0.61 V |

Capture the baseline on jack insertion and threshold as a fraction of it, so electret variation
between headsets does not matter. Mute the ADC path on a detected press - shorting the mic
mid-stream makes an audible thump.

**Hook switch = persistent 0 Ω short.** On-hook shorts the mic line, off-hook opens it. One
contact gives hook detection *and* automatic mic muting, with the largest detection margin of
any button band. A handset then looks like a headset whose button is held down in the cradle.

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
| Grove/HY2.0 cable, passives for the optional DC tap | 2 |
| USB-C supply | 3 |
| Printed wall cradle | 2 |
| **Total** | **~65** |

Headset or handset is separate: $8-25 for a stock TRRS headset, $5-20 for a handset depending on
whether it is surplus or new. Six stations land near $390 plus transducers.

## References

- [M5Stack CoreS3](https://docs.m5stack.com/en/core/CoreS3)
- [M5Stack Module Audio](https://docs.m5stack.com/en/module/Module-Audio) /
  [driver source](https://github.com/m5stack/M5Module-Audio)
- [ESP32-S3 errata](https://docs.espressif.com/projects/esp-chip-errata/en/latest/esp32s3/03-errata-description/index.html),
  [ESP-FAQ on touch](https://docs.espressif.com/projects/esp-faq/en/latest/software-framework/peripherals/touch.html)
- [TI TS3A227E](https://www.ti.com/product/TS3A227E) - the proper way to decode headset buttons,
  rejected here as a QFN-only part not worth a PCBA run at six units.
