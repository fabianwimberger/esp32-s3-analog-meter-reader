#include "board.h"

#include "driver/gpio.h"

void board_led_init(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = 1ULL << BOARD_LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io_conf);
    board_led_set(false);
}

void board_led_set(bool on)
{
    gpio_set_level(BOARD_LED_GPIO, BOARD_LED_ACTIVE_LOW ? !on : on);
}
