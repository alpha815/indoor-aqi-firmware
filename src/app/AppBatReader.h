#pragma once
// Battery voltage via ADC + resistor divider.

#include <stdint.h>

void battery_init(int8_t pin, float divider);
float battery_read_v(void);         // averaged, eFuse-calibrated; NAN if not initialised
uint8_t battery_percent(float v);   // rough LiPo resting-voltage estimate, meaningless while charging
