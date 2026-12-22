#include <Arduino.h>

#include "AppStatusLed.h"
#include "Board.h"

static bool s_on;

static void write_pin(bool on)
{
  bool level = BOARD_LED_ACTIVE_LOW ? !on : on;
  digitalWrite(BOARD_LED_STATUS, level ? HIGH : LOW);
}

void status_led_init(void)
{
  pinMode(BOARD_LED_STATUS, OUTPUT);
  s_on = false;
  write_pin(false);
}

void status_led_set(bool on)
{
  if (on == s_on)
    return;
  s_on = on;
  write_pin(on);
}
