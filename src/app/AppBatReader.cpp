#include <Arduino.h>
#include "AppBatReader.h"
#include "AppDefault.h"

static int8_t s_pin = -1;
static float s_divider = 2.0f;

void battery_init(int8_t pin, float divider)
{
  s_pin = pin;
  s_divider = divider;
  analogReadMilliVolts(s_pin);              // sets the pin up as an ADC channel
  analogSetPinAttenuation(s_pin, ADC_11db); // ~3.1 V max at the pin
}

float battery_read_v(void)
{
  if (s_pin < 0)
    return NAN;
  uint32_t sum = 0;
  for (int i = 0; i < APP_VBAT_SAMPLES; i++)
    sum += analogReadMilliVolts(s_pin);
  return (float)sum / APP_VBAT_SAMPLES / 1000.0f * s_divider;
}

uint8_t battery_percent(float v)
{
  // Typical resting LiPo curve, descending.
  static const float volts[] = {4.20f, 4.15f, 4.11f, 4.08f, 4.02f, 3.98f, 3.95f, 3.91f, 3.87f, 3.85f, 3.84f,
                                3.82f, 3.80f, 3.79f, 3.77f, 3.75f, 3.73f, 3.71f, 3.69f, 3.61f, 3.27f};
  static const uint8_t pct[] = {100, 95, 90, 85, 80, 75, 70, 65, 60, 55, 50,
                                45, 40, 35, 30, 25, 20, 15, 10, 5, 0};
  const int n = sizeof(volts) / sizeof(volts[0]);

  if (isnan(v) || v <= volts[n - 1])
    return 0;
  if (v >= volts[0])
    return 100;
  for (int i = 1; i < n; i++)
  {
    if (v >= volts[i])
    {
      float f = (v - volts[i]) / (volts[i - 1] - volts[i]);
      return (uint8_t)(pct[i] + f * (pct[i - 1] - pct[i]) + 0.5f);
    }
  }
  return 0;
}
