#pragma once

#include <stdbool.h>

// Illumination LEDs on board.h's BOARD_LIGHT_GPIOS, all on or all off.
// camera_sensor lights them only while the camera is powered.
void illumination_init(void);

void illumination_set(bool on);
