#pragma once
// Activity status LED.

#include <stdbool.h>

void status_led_init(void); // LED off
void status_led_set(bool on);
