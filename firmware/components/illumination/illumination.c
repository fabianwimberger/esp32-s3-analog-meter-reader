#include "illumination.h"

#include "board.h"
#include "driver/gpio.h"

static const int s_gpios[BOARD_LIGHT_COUNT] = BOARD_LIGHT_GPIOS;

void illumination_init(void)
{
    uint64_t mask = 0;
    for (int i = 0; i < BOARD_LIGHT_COUNT; i++) {
        mask |= 1ULL << s_gpios[i];
    }
    gpio_config_t io_conf = {
        .pin_bit_mask = mask,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io_conf);
    illumination_set(false);
}

void illumination_set(bool on)
{
    for (int i = 0; i < BOARD_LIGHT_COUNT; i++) {
        gpio_set_level(s_gpios[i], on ? 1 : 0);
    }
}
