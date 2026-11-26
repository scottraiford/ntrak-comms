#include "board.h"
#include "driver/gpio.h"
#include "driver/ledc.h"

#define LED_RES   LEDC_TIMER_13_BIT
#define LED_MAX   ((1 << 13) - 1)

void board_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BOARD_RF_SWITCH_EN_GPIO) | (1ULL << BOARD_RF_ANT_SELECT_GPIO),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);
    gpio_set_level(BOARD_RF_SWITCH_EN_GPIO, 0);
    gpio_set_level(BOARD_RF_ANT_SELECT_GPIO, BOARD_RF_ANT_EXTERNAL);

    gpio_config_t btn = { .pin_bit_mask = 1ULL << BOARD_BUTTON_GPIO, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&btn);

    ledc_timer_config_t t = { .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LED_RES,
                              .timer_num = LEDC_TIMER_0, .freq_hz = 4000, .clk_cfg = LEDC_AUTO_CLK };
    ledc_timer_config(&t);
    ledc_channel_config_t c = { .gpio_num = BOARD_LED_GPIO, .speed_mode = LEDC_LOW_SPEED_MODE,
                                .channel = LEDC_CHANNEL_0, .timer_sel = LEDC_TIMER_0, .duty = 0,
                                .flags.output_invert = BOARD_LED_ACTIVE_LOW };
    ledc_channel_config(&c);
}

void board_antenna(bool external) { gpio_set_level(BOARD_RF_ANT_SELECT_GPIO, external ? 1 : 0); }

bool board_button_pressed(void) { return gpio_get_level(BOARD_BUTTON_GPIO) == 0; }

void board_led(float level)
{
    if (level < 0) level = 0;
    if (level > 1) level = 1;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, (uint32_t)(level * LED_MAX + 0.5f));
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}
