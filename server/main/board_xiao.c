#include "board.h"
#include "driver/gpio.h"

void board_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BOARD_RF_SWITCH_EN_GPIO) | (1ULL << BOARD_RF_ANT_SELECT_GPIO),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);
    gpio_set_level(BOARD_RF_SWITCH_EN_GPIO, 0);
    gpio_set_level(BOARD_RF_ANT_SELECT_GPIO, BOARD_RF_ANT_EXTERNAL);
}
