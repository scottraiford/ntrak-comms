// M5Stack CoreS3 / CoreS3 SE with the Module Audio on the M-Bus.
//
// *** NEVER RUN ON HARDWARE. ***  Every sequence below is transcribed from
// M5's published sources (M5Unified src/utility/Power_Class.inl and
// M5Unified.inl, M5GFX src/M5GFX.cpp and lgfx/v1/panel/Panel_ILI9342.hpp,
// M5Module-Audio src/es8388.cpp and M5Module_Audio.cpp), not from a bench.
// Where this file departs from those sources, or where the sources were
// silent, the line is marked UNVERIFIED with the reason. docs/hardware.md
// carries the bring-up checklist that turns each of those into a fact.

#include "bsp/bsp.h"
#include "sdkconfig.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "driver/spi_master.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_ft5x06.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rom/ets_sys.h"

static const char *TAG = "bsp";

// ---------------------------------------------------------------- pins and addresses (M5Unified pin tables)

#define PIN_I2C_SDA   12     // internal bus; shared with Port A's peers? No - Port A is G1/G2
#define PIN_I2C_SCL   11
#define PIN_LCD_SCLK  36
#define PIN_LCD_MOSI  37
#define PIN_LCD_DC    35     // M5GFX multiplexes this pin as MISO when CS is high; we never read the panel
#define PIN_LCD_CS     3
#define PIN_TOUCH_INT 21     // AW9523B INTN, driven by the FT6336U's INT on P1_2; we poll instead

// Module Audio on the M-Bus, with its PIN SWITCH at B on every station (decided 2026-10-26):
// bit clock on bus pin 24 (G0), MCLK on pin 22 (G7), as M5Module_Audio.cpp's ESP32-S3 branch
// has it. The switch exchanges those two pins: the first bench unit arrived at A, where the
// clocks are the other way round - every ADC sample read exactly zero and nothing played until
// the firmware matched it. A module left at A needs these two defines exchanged. G0 is a
// strapping pin; it carries the bit clock after boot.
#define PIN_I2S_BCK    0
#define PIN_I2S_MCLK   7
#define PIN_I2S_WS     6
#define PIN_I2S_DOUT  13     // shared with the onboard AW88298's input: harmless, it only listens
#define PIN_I2S_DIN   14     // shared with the onboard ES7210's output: see ALDO2 below

#define ADDR_AXP2101  0x34
#define ADDR_AW9523B  0x58
#define ADDR_AW88298  0x36
#define ADDR_ES8388   0x10
#define ADDR_STM32    0x33   // Module Audio helper MCU
#define ADDR_TOUCH    0x38

#define I2C_SLOW_HZ   100000
#define I2C_FAST_HZ   400000
#define I2C_TIMEOUT   50

// ---------------------------------------------------------------- I2C helpers

static i2c_master_bus_handle_t bus;
static i2c_master_dev_handle_t axp, aw, amp, codec, stm;

static esp_err_t add_dev(uint16_t addr, uint32_t hz, i2c_master_dev_handle_t *out)
{
    i2c_device_config_t cfg = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = hz };
    return i2c_master_bus_add_device(bus, &cfg, out);
}

static esp_err_t wr8(i2c_master_dev_handle_t d, uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    return i2c_master_transmit(d, b, 2, I2C_TIMEOUT);
}

static esp_err_t rd8(i2c_master_dev_handle_t d, uint8_t reg, uint8_t *val)
{
    return i2c_master_transmit_receive(d, &reg, 1, val, 1, I2C_TIMEOUT);
}

static esp_err_t bit8(i2c_master_dev_handle_t d, uint8_t reg, uint8_t mask, bool on)
{
    uint8_t v;
    esp_err_t err = rd8(d, reg, &v);
    if (err != ESP_OK) return err;
    v = on ? (v | mask) : (v & ~mask);
    return wr8(d, reg, v);
}

// AW88298 registers are 16-bit big-endian (M5Unified _speaker_enabled_cb_cores3).
static esp_err_t wr16(i2c_master_dev_handle_t d, uint8_t reg, uint16_t val)
{
    uint8_t b[3] = { reg, (uint8_t)(val >> 8), (uint8_t)val };
    return i2c_master_transmit(d, b, 3, I2C_TIMEOUT);
}

// ---------------------------------------------------------------- AW9523B expander (Power_Class.inl, M5GFX.cpp)

#define AW_P0_OUT      0x02
#define AW_P1_OUT      0x03
#define AW_P0_BUS_EN   0x02  // P0_1: M-Bus 5 V
#define AW_P0_AMP_EN   0x04  // P0_2: AW88298 enable
#define AW_P0_USB_EN   0x20  // P0_5: USB OTG 5 V
#define AW_P1_LCD_RST  0x02  // P1_1
#define AW_P1_BOOST_EN 0x80  // P1_7: SY7088 boost, needed before BUS_EN or USB_EN

#define AW_P0_TOUCH_RST 0x01 // P0_0: FT6336U reset, held high
#define AW_P1_CAM_RST  0x01  // P1_0: camera reset; nothing on the SE
#define AW_CONFIG_P0   0x04
#define AW_CONFIG_P1   0x05
#define AW_GCR         0x11
#define AW_LEDMODE_P0  0x12
#define AW_LEDMODE_P1  0x13

// M5GFX's autodetect (M5GFX.cpp, CoreS3 branch) configures the expander before
// anything else touches it: P0_3/P0_4 and P1_2/P1_3 (TOUCH_INT, AW_INT) as
// inputs, the rest outputs, port 0 push-pull, every pin in GPIO (not LED)
// mode, TOUCH_RST / LCD_RST / CAM_RST / BOOST_EN high. An earlier reading of
// this file claimed M5 writes no direction registers; it does, here.
static esp_err_t expander_init(void)
{
    esp_err_t err = bit8(aw, AW_P0_OUT, AW_P0_TOUCH_RST, true);
    if (err != ESP_OK) return err;
    bit8(aw, AW_P1_OUT, AW_P1_BOOST_EN | AW_P1_LCD_RST | AW_P1_CAM_RST, true);
    wr8(aw, AW_CONFIG_P0, 0x18);
    wr8(aw, AW_CONFIG_P1, 0x0C);
    wr8(aw, AW_GCR, 0x10);
    wr8(aw, AW_LEDMODE_P0, 0xFF);
    return wr8(aw, AW_LEDMODE_P1, 0xFF);
}

// M-Bus 5 V with M5's inrush precharge (_core_s3_bus_precharge): short pulses
// of increasing width before leaving it on.
static esp_err_t bus_5v_enable(void)
{
    esp_err_t err = bit8(aw, AW_P1_OUT, AW_P1_BOOST_EN, true);
    if (err != ESP_OK) return err;
    for (int i = 1; i <= 8; i++) {
        bit8(aw, AW_P0_OUT, AW_P0_BUS_EN, true);
        ets_delay_us(i * 16);
        bit8(aw, AW_P0_OUT, AW_P0_BUS_EN, false);
        ets_delay_us(100);
    }
    return bit8(aw, AW_P0_OUT, AW_P0_BUS_EN, true);
}

// ---------------------------------------------------------------- AXP2101 PMIC (Power_Class::begin, CoreS3 branch)

static esp_err_t pmic_init(void)
{
    uint8_t id = 0;
    esp_err_t err = rd8(axp, 0x03, &id);
    if (err != ESP_OK) return err;
    if (id != 0x4A) { ESP_LOGE(TAG, "AXP2101 id 0x%02x, expected 0x4A", id); return ESP_ERR_NOT_FOUND; }

    bit8(axp, 0x23, 0x1F, false);                 // DCDC1-5 under-voltage power-off disabled
    // LDO enables, as M5 writes them: 0xBF, ALDO1-4, BLDO1-2, DLDO1. An earlier
    // version left ALDO2 (the ES7210's 3.3 V) off to keep the onboard mic ADC off
    // G14; on the bench the ES8388's data never reached G14 that way - every
    // input read exact zeros with the noise gate off - consistent with the
    // unpowered ES7210 clamping the line. Powered and never configured, it is
    // expected to leave its output alone, as M5's Module Audio examples rely on.
    // Input arrived with it on (and the clocks right); whether off would also work is untested.
    wr8(axp, 0x90, 0xBF);
    wr8(axp, 0x92, 18 - 5);                       // ALDO1 1.8 V  (AW88298)
    wr8(axp, 0x93, 33 - 5);                       // ALDO2 3.3 V  (ES7210)
    wr8(axp, 0x94, 33 - 5);                       // ALDO3 3.3 V  (camera; harmless on the SE)
    wr8(axp, 0x95, 33 - 5);                       // ALDO4 3.3 V  (TF card)
    wr8(axp, 0x27, 0x00);                         // power key: 1 s on, 4 s off
    wr8(axp, 0x69, 0x11);                         // charge LED
    wr8(axp, 0x10, 0x30);                         // PMU common config
    wr8(axp, 0x30, 0x0F);                         // ADC enables
    wr8(axp, 0x64, 0x03);                         // charge voltage 4.2 V
    bit8(axp, 0x50, 0x10, true);                  // TS pin as external input
    return ESP_OK;
}

// Backlight is DLDO1 (M5GFX Light_M5StackCoreS3): raw 20..28 = 2.5..3.3 V.
static esp_err_t backlight(uint8_t brightness_0_255)
{
    esp_err_t err = bit8(axp, 0x90, 0x80, true);
    if (err != ESP_OK) return err;
    return wr8(axp, 0x99, (uint8_t)((brightness_0_255 + 641) >> 5));
}

// ---------------------------------------------------------------- Module Audio: STM32 helper and ES8388

#define STM_MIC_JACK       0x00  // TRS mic-only jack path: 0 closed, 1 open
#define STM_HP_MODE        0x10  // 0 CTIA, 1 OMTP
#define STM_HEADSET_MIC    0x11  // TRRS headset mic path: resets to CLOSED at power-up
#define STM_HP_INSERTED    0x20  // read-only
#define STM_FW_VERSION     0xFE  // read-only
#define STM_LED_BRIGHTNESS 0x30  // 0..100 %, kept in the helper's flash: written only when it differs
#define STM_LEDS           0x40  // three WS2812C, R G B each, 0x40-0x48

// es8388.cpp init(), in order, then our sample rate, width and gain. Departures, from the bench
// (2026-10-26): ADCCONTROL10 (0x12) MAXGAIN 011, the ALC's boost capped at +11.5 dB, not
// +23.5 dB - in pauses it pulled the far end's echo up to speech level; ADCCONTROL11 (0x13) ALCLVL 0100, an ALC target of -10.5 dBFS, not the library's
// -1.5 dBFS, where speech clipped at full scale; and the output turned up - the DAC's digital
// volume (0x1A/0x1B) at 0 dB, not -2.5, and OUT1, the headphone pair (0x2E/0x2F), at
// ES8388_OUT1_VOL, not the library's 0x12 = -18 dB, where a headset was too quiet. OUT1 is
// -45 dB + 1.5 dB per step: 0x1E is 0 dB, 0x21 the maximum, +4.5 dB.
#define ES8388_OUT1_VOL 0x21          // +4.5 dB, the maximum (bench: 0 dB was still quiet)
static const uint8_t es8388_init[][2] = {
    { 0x08, 0x00 }, { 0x02, 0xFF }, { 0x2B, 0x80 }, { 0x00, 0x05 }, { 0x01, 0x40 },
    { 0x03, 0x00 }, { 0x0A, 0x00 }, { 0x0B, 0x00 }, { 0x09, 0x88 },
    { 0x0C, 0x2C }, { 0x0D, 0x02 }, { 0x0F, 0x28 }, { 0x10, 0x00 }, { 0x11, 0x00 },
    { 0x12, 0xDA }, { 0x13, 0x40 }, { 0x14, 0x12 }, { 0x15, 0x06 }, { 0x16, 0xC3 },
    { 0x04, 0x3F }, { 0x17, 0x18 }, { 0x18, 0x02 },
    { 0x19, 0x00 }, { 0x1A, 0x00 }, { 0x1B, 0x00 }, { 0x26, 0x00 }, { 0x27, 0x90 }, { 0x28, 0x38 }, { 0x29, 0x38 }, { 0x2A, 0x90 }, { 0x2B, 0x80 },
    { 0x2E, ES8388_OUT1_VOL }, { 0x2F, ES8388_OUT1_VOL }, { 0x30, 0x00 }, { 0x31, 0x00 }, { 0x02, 0x00 },
};

// ADCCONTROL5 / DACCONTROL2: the MCLK:LRCK ratio. es8388.cpp's setSampleRate table assumes a
// fixed ~12.288 MHz MCLK (its 24 kHz entry is MCLK/512); our I2S driver makes MCLK = 256 x fs
// for every rate, so the ratio is always 256, code 0x02. The table's 0x04 ran the codec at half
// the link's rate and the ADC produced nothing (bench, 2026-10-26).
static uint8_t es8388_ratio(int rate)
{
    (void)rate;
    return 0x02;
}

#define MIC_GAIN_STEPS 6     // 3 dB per step: 18 dB. UNVERIFIED: a headset electret into LIN1 may want 12-24 dB

static esp_err_t module_audio_init(int sample_rate)
{
    // The helper MCU: route the TRRS headset mic in, the TRS mic jack out,
    // CTIA wiring. 0x11 is CLOSED after every power-up (library README).
    // Order matters: on the bench, writing 0x00 or 0x10 after 0x11 left the headset mic
    // closed again, so the headset mic goes last and is read back.
    // Firmware 0x01 has no 0x11 (bench: it reads back stale); its 0x00 is the mic bias the
    // headset's electret needs, as M5's examples set it. On, until a bench says otherwise.
    esp_err_t err = wr8(stm, STM_MIC_JACK, 1);
    if (err != ESP_OK) { ESP_LOGE(TAG, "Module Audio helper not answering at 0x%02x", ADDR_STM32); return err; }
    wr8(stm, STM_HP_MODE, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    wr8(stm, STM_HEADSET_MIC, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
    // The published helper firmware source (2025-02) has no 0x11 handler; the
    // library that added it is newer. A module whose firmware predates it ignores
    // the write, and the headset mic never reaches the codec: update the module's
    // firmware (M5Module-Audio-Internal-FW) before chasing the analog path.
    uint8_t fw = 0, mic = 0;
    rd8(stm, STM_FW_VERSION, &fw);
    rd8(stm, STM_HEADSET_MIC, &mic);
    ESP_LOGI(TAG, "Module Audio helper firmware 0x%02x, headset mic %s", fw, mic == 1 ? "open" : "NOT open - firmware too old?");

    for (size_t i = 0; i < sizeof es8388_init / sizeof es8388_init[0]; i++) {
        err = wr8(codec, es8388_init[i][0], es8388_init[i][1]);
        if (err != ESP_OK) { ESP_LOGE(TAG, "ES8388 write %02x failed", es8388_init[i][0]); return err; }
    }
    wr8(codec, 0x08, 0x00);                                   // slave; MCLK = 256 x fs from the ESP
    wr8(codec, 0x0D, es8388_ratio(sample_rate));
    wr8(codec, 0x18, es8388_ratio(sample_rate));
    wr8(codec, 0x09, (uint8_t)((MIC_GAIN_STEPS << 4) | MIC_GAIN_STEPS));
    // Bench, 2026-10-26: the TRRS headset mic reaches RIN1 - the ADC's right channel, the
    // right I2S slot (AUDIO_MIC_SLOT). LIN1 is the TRS line/mic jack; LIN2/RIN2 carry the
    // headphone output back. ADCCONTROL2 stays at LIN1/RIN1 (0x0A = 0x00), as the library has it.
    return ESP_OK;
}

// Bring-up aid: what the ES8388 and the helper actually hold after init, so a
// write that did not stick shows up in the log rather than as silence.
static void module_audio_dump(void)
{
    char line[200];
    for (int base = 0; base < 0x35; base += 16) {
        int n = snprintf(line, sizeof line, "ES8388 %02x:", base);
        for (int r = base; r < base + 16 && r < 0x35; r++) {
            uint8_t v = 0;
            if (rd8(codec, (uint8_t)r, &v) != ESP_OK) n += snprintf(line + n, sizeof line - n, " --");
            else n += snprintf(line + n, sizeof line - n, " %02x", v);
        }
        ESP_LOGI(TAG, "%s", line);
    }
    uint8_t mic = 0, mode = 0, hsmic = 0, ins = 0;
    rd8(stm, STM_MIC_JACK, &mic); rd8(stm, STM_HP_MODE, &mode); rd8(stm, STM_HEADSET_MIC, &hsmic); rd8(stm, STM_HP_INSERTED, &ins);
    ESP_LOGI(TAG, "helper: TRS mic %u, mode %s, headset mic %u, plug %s", mic, mode ? "OMTP" : "CTIA", hsmic, ins ? "inserted" : "out");
}

// The Module Audio's three LEDs, all one colour (0xRRGGBB; 0 = off), in one write.
esp_err_t bsp_module_leds(uint32_t rgb)
{
    if (!stm) return ESP_ERR_INVALID_STATE;
    uint8_t buf[10] = { STM_LEDS };
    for (int i = 0; i < 3; i++) {
        buf[1 + 3 * i] = (uint8_t)(rgb >> 16);
        buf[2 + 3 * i] = (uint8_t)(rgb >> 8);
        buf[3 + 3 * i] = (uint8_t)rgb;
    }
    return i2c_master_transmit(stm, buf, sizeof buf, I2C_TIMEOUT);
}

// 0..100 %. The helper keeps it in its own flash, so it is written only when it differs.
esp_err_t bsp_module_led_brightness(uint8_t percent)
{
    if (!stm) return ESP_ERR_INVALID_STATE;
    uint8_t now = 0;
    if (percent > 100) percent = 100;
    if (rd8(stm, STM_LED_BRIGHTNESS, &now) == ESP_OK && now == percent) return ESP_OK;
    return wr8(stm, STM_LED_BRIGHTNESS, percent);
}

bool bsp_headset_present(void)
{
    uint8_t v = 0;
    return stm && rd8(stm, STM_HP_INSERTED, &v) == ESP_OK && v == 1;
}

// ---------------------------------------------------------------- onboard speaker (AW88298)

esp_err_t bsp_speaker_set_muted(bool muted)
{
    if (!amp) return ESP_ERR_INVALID_STATE;
    if (muted) {
        wr16(amp, 0x04, 0x4000);                              // I2SEN=0
        return bit8(aw, AW_P0_OUT, AW_P0_AMP_EN, false);
    }
    bit8(aw, AW_P0_OUT, AW_P0_AMP_EN, true);
    wr16(amp, 0x61, 0x0673);                                  // boost mode disabled
    wr16(amp, 0x04, 0x4040);                                  // I2SEN=1 AMPPD=0 PWDN=0
    wr16(amp, 0x05, 0x0008);
    wr16(amp, 0x06, 0x14C0 | 6);                              // rate table index for 24 kHz (rate_tbl[6] = 15 >= 11)
    return wr16(amp, 0x0C, 0x0064);                           // full volume; alert tones only
}

// ---------------------------------------------------------------- entry points

esp_err_t bsp_init(void)
{
    i2c_master_bus_config_t bc = {
        .i2c_port = I2C_NUM_1, .sda_io_num = PIN_I2C_SDA, .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bc, &bus);
    if (err != ESP_OK) return err;
    if ((err = add_dev(ADDR_AXP2101, I2C_SLOW_HZ, &axp)) != ESP_OK) return err;
    if ((err = add_dev(ADDR_AW9523B, I2C_SLOW_HZ, &aw)) != ESP_OK) return err;
    if ((err = add_dev(ADDR_AW88298, I2C_FAST_HZ, &amp)) != ESP_OK) return err;
    if ((err = add_dev(ADDR_ES8388, I2C_SLOW_HZ, &codec)) != ESP_OK) return err;
    if ((err = add_dev(ADDR_STM32, I2C_SLOW_HZ, &stm)) != ESP_OK) return err;

    if ((err = expander_init()) != ESP_OK) return err;        // M5GFX does this before touching the PMIC
    if ((err = pmic_init()) != ESP_OK) return err;
    if ((err = bus_5v_enable()) != ESP_OK) return err;        // the module hangs off the M-Bus
    vTaskDelay(pdMS_TO_TICKS(50));                            // let the module's MCU and codec come up
    bsp_speaker_set_muted(true);                              // the onboard amp stays silent
    err = module_audio_init(24000);
    if (err != ESP_OK) ESP_LOGW(TAG, "Module Audio not initialised: %s", esp_err_to_name(err));
    else {
        module_audio_dump();
        bsp_module_leds(0);
    }
    return err;
}

// ---- display: ILI9342C (or E) over SPI2, reset through the expander, backlight through the PMIC ----

// Panel_ILI9342.hpp list0, minus SLPOUT/DISPON which esp_lcd sends itself.
static const ili9341_lcd_init_cmd_t ili9342c_cmds[] = {
    { 0xC8, (uint8_t[]){ 0xFF, 0x93, 0x42 }, 3, 0 },
    { 0xC0, (uint8_t[]){ 0x12, 0x12 }, 2, 0 },
    { 0xC1, (uint8_t[]){ 0x03 }, 1, 0 },
    { 0xC5, (uint8_t[]){ 0xF2 }, 1, 0 },
    { 0xB0, (uint8_t[]){ 0xE0 }, 1, 0 },
    { 0xF6, (uint8_t[]){ 0x01, 0x00, 0x00 }, 3, 0 },
    { 0xE0, (uint8_t[]){ 0x00,0x0C,0x11,0x04,0x11,0x08,0x37,0x89,0x4C,0x06,0x0C,0x0A,0x2E,0x34,0x0F }, 15, 0 },
    { 0xE1, (uint8_t[]){ 0x00,0x0B,0x11,0x05,0x13,0x09,0x33,0x67,0x48,0x07,0x0E,0x0B,0x2E,0x33,0x0F }, 15, 0 },
    { 0xB6, (uint8_t[]){ 0x08, 0x82, 0x1D, 0x04 }, 4, 0 },
    { 0x38, NULL, 0, 0 },                                     // idle mode off
};

// Later CoreS3 units ship an ILI9342E: same glass, different command set (EXTC
// is DDh, power and gamma registers differ) - M5GFX: "the ILI9342C list must not
// be sent to it". Panel_ILI9342E list0. M5GFX tells them apart by writing DDh=01
// and CBh=1C and reading them back through D9h; that read needs the D/C-as-MISO
// trick on G35 that esp_lcd does not do, so the choice is a build option here
// (CONFIG_NTRAK_LCD_ILI9342E) until a bench says which panel these units carry.
static const ili9341_lcd_init_cmd_t ili9342e_cmds[] = {
    { 0xDD, (uint8_t[]){ 0x01 }, 1, 0 },
    { 0xD5, (uint8_t[]){ 0x00 }, 1, 0 },
    { 0xB1, (uint8_t[]){ 0x22 }, 1, 0 },
    { 0xC8, (uint8_t[]){ 0x38 }, 1, 0 },
    { 0xCB, (uint8_t[]){ 0x1C }, 1, 0 },
    { 0xC9, (uint8_t[]){ 0x1A }, 1, 0 },
    { 0xCA, (uint8_t[]){ 0x1A }, 1, 0 },
    { 0xB7, (uint8_t[]){ 0x5A, 0x41, 0x11, 0x19 }, 4, 0 },
    { 0xE4, (uint8_t[]){ 0x04,0x08,0x11,0x06,0x12,0x07,0x3A,0x76,0x47,0x07,0x0F,0x0A,0x11,0x19,0x05 }, 15, 0 },
    { 0xE5, (uint8_t[]){ 0x02,0x03,0x07,0x06,0x12,0x07,0x36,0x5F,0x48,0x06,0x10,0x0C,0x16,0x14,0x09 }, 15, 0 },
    { 0x38, NULL, 0, 0 },                                     // idle mode off
};

#ifdef CONFIG_NTRAK_LCD_ILI9342E
#define LCD_IS_E 1
#else
#define LCD_IS_E 0
#endif

static esp_lcd_panel_handle_t panel;
static esp_lcd_panel_io_handle_t panel_io;
static esp_lcd_touch_handle_t touch;

esp_err_t bsp_display_init(bsp_display_t *out)
{
    if (!bus) return ESP_ERR_INVALID_STATE;
    // Reset through AW9523B P1_1, as M5GFX does.
    bit8(aw, AW_P1_OUT, AW_P1_LCD_RST, false);
    vTaskDelay(pdMS_TO_TICKS(10));
    bit8(aw, AW_P1_OUT, AW_P1_LCD_RST, true);
    vTaskDelay(pdMS_TO_TICKS(120));

    spi_bus_config_t sc = {
        .sclk_io_num = PIN_LCD_SCLK, .mosi_io_num = PIN_LCD_MOSI, .miso_io_num = -1,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = 320 * 40 * 2,
    };
    esp_err_t err = spi_bus_initialize(SPI2_HOST, &sc, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) return err;
    esp_lcd_panel_io_spi_config_t ioc = {
        .dc_gpio_num = PIN_LCD_DC, .cs_gpio_num = PIN_LCD_CS, .pclk_hz = 40 * 1000 * 1000,
        .lcd_cmd_bits = 8, .lcd_param_bits = 8, .spi_mode = 0, .trans_queue_depth = 10,
    };
    if ((err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &ioc, &panel_io)) != ESP_OK) return err;
    ili9341_vendor_config_t vendor = LCD_IS_E
        ? (ili9341_vendor_config_t){ .init_cmds = ili9342e_cmds, .init_cmds_size = sizeof ili9342e_cmds / sizeof ili9342e_cmds[0] }
        : (ili9341_vendor_config_t){ .init_cmds = ili9342c_cmds, .init_cmds_size = sizeof ili9342c_cmds / sizeof ili9342c_cmds[0] };
    esp_lcd_panel_dev_config_t pc = {
        .reset_gpio_num = -1, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR, .bits_per_pixel = 16, .vendor_config = &vendor,
    };
    if ((err = esp_lcd_new_panel_ili9341(panel_io, &pc, &panel)) != ESP_OK) return err;
    esp_lcd_panel_reset(panel);
    esp_lcd_panel_init(panel);
    esp_lcd_panel_invert_color(panel, true);                  // Panel_M5StackCoreS3: invert = true
    // UNVERIFIED: orientation. M5GFX uses offset_rotation 3 + rotation 1 on a
    // 320x240-native controller; if the image is mirrored or upside down,
    // adjust esp_lcd_panel_mirror / swap_xy here.
    esp_lcd_panel_disp_on_off(panel, true);
    backlight(160);

    // Touch: FT6336U on the internal bus, FT5x06 register map, polled.
    esp_lcd_panel_io_i2c_config_t tio = ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
    tio.scl_speed_hz = I2C_FAST_HZ;
    esp_lcd_panel_io_handle_t touch_io;
    if ((err = esp_lcd_new_panel_io_i2c(bus, &tio, &touch_io)) != ESP_OK) return err;
    esp_lcd_touch_config_t tc = {
        .x_max = 320, .y_max = 240, .rst_gpio_num = -1, .int_gpio_num = -1, .levels = { 0 }, .flags = { 0 },
    };
    if ((err = esp_lcd_touch_new_i2c_ft5x06(touch_io, &tc, &touch)) != ESP_OK) return err;

    out->panel = panel;
    out->io = panel_io;
    return ESP_OK;
}

esp_err_t bsp_touch_read(touch_point_t *pts, int max, int *count)
{
    *count = 0;
    if (!touch) return ESP_ERR_INVALID_STATE;
    esp_lcd_touch_read_data(touch);
    uint16_t x[TOUCH_MAX_POINTS], y[TOUCH_MAX_POINTS];
    uint8_t n = 0;
    if (max > TOUCH_MAX_POINTS) max = TOUCH_MAX_POINTS;
    if (esp_lcd_touch_get_coordinates(touch, x, y, NULL, &n, (uint8_t)max)) {
        for (int i = 0; i < n; i++) { pts[i].x = (int16_t)x[i]; pts[i].y = (int16_t)y[i]; }
        *count = n;
    }
    return ESP_OK;
}

// ---- audio: full-duplex I2S to the Module Audio's ES8388 ----

esp_err_t bsp_audio_init(bsp_audio_t *out, int sample_rate)
{
    if (!bus) return ESP_ERR_INVALID_STATE;
    i2s_chan_handle_t tx, rx;
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cc.dma_desc_num = 4;
    cc.dma_frame_num = 480;                                   // one 20 ms frame per descriptor
    cc.auto_clear_after_cb = true;                            // an underrun plays silence, not the last buffer again
    esp_err_t err = i2s_new_channel(&cc, &tx, &rx);
    if (err != ESP_OK) return err;
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = { .mclk = PIN_I2S_MCLK, .bclk = PIN_I2S_BCK, .ws = PIN_I2S_WS, .dout = PIN_I2S_DOUT, .din = PIN_I2S_DIN },
    };
    sc.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;        // the ES8388 ratio codes assume 256 x fs
    if ((err = i2s_channel_init_std_mode(tx, &sc)) != ESP_OK) return err;
    if ((err = i2s_channel_init_std_mode(rx, &sc)) != ESP_OK) return err;
    if ((err = i2s_channel_enable(tx)) != ESP_OK) return err;
    if ((err = i2s_channel_enable(rx)) != ESP_OK) return err;
    out->tx = tx;
    out->rx = rx;
    return ESP_OK;
}
