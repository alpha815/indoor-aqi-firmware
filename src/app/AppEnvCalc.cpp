#include "AppEnvCalc.h"

#include <math.h>
#include <string.h>

float dew_point(float t, float rh)
{
  const float a = 17.62f;
  const float b = 243.12f;
  if (rh < 0.1f)
    rh = 0.1f; // log(0) guard
  if (rh > 100.0f)
    rh = 100.0f;
  float g = logf(rh / 100.0f) + a * t / (b + t);
  return b * g / (a - g);
}

// ---------------- averaging ----------------

void env_avg_reset(env_avg_t *a)
{
  memset(a, 0, sizeof(*a));
}

void env_avg_add(env_avg_t *a, const float *v, uint8_t count)
{
  if (count > ENV_AVG_MAX)
    count = ENV_AVG_MAX;
  for (uint8_t i = 0; i < count; i++)
    a->sum[i] += v[i];
  a->n++;
}

bool env_avg_mean(const env_avg_t *a, float *out, uint8_t count)
{
  if (a->n == 0)
    return false;
  if (count > ENV_AVG_MAX)
    count = ENV_AVG_MAX;
  for (uint8_t i = 0; i < count; i++)
    out[i] = (float)(a->sum[i] / a->n);
  return true;
}

// ---------------- CO2 stability ----------------

void co2_hist_reset(co2_hist_t *h)
{
  memset(h, 0, sizeof(*h));
}

void co2_hist_add(co2_hist_t *h, uint32_t now_ms, uint16_t ppm)
{
  h->ms[h->head] = now_ms;
  h->ppm[h->head] = ppm;
  h->head = (uint8_t)((h->head + 1) % CO2_HIST_MAX);
  if (h->n < CO2_HIST_MAX)
    h->n++;
}

bool co2_hist_stable(const co2_hist_t *h, uint32_t now_ms, uint32_t window_ms, uint8_t min_n, uint16_t max_spread,
                     int32_t *spread)
{
  uint16_t lo = UINT16_MAX, hi = 0;
  uint8_t count = 0;
  for (uint8_t i = 0; i < h->n; i++)
  {
    uint8_t idx = (uint8_t)((h->head + CO2_HIST_MAX - 1 - i) % CO2_HIST_MAX); // newest first
    if (now_ms - h->ms[idx] > window_ms)
      break;
    uint16_t v = h->ppm[idx];
    if (v < lo)
      lo = v;
    if (v > hi)
      hi = v;
    count++;
  }
  if (count < min_n || count == 0)
  {
    if (spread)
      *spread = -1;
    return false;
  }
  if (spread)
    *spread = hi - lo;
  return hi - lo <= max_spread;
}

// ---------------- schedule ----------------

bool sps_clean_due(uint32_t now_epoch, uint32_t last_epoch, uint8_t days)
{
  if (days == 0 || now_epoch == 0)
    return false;
  if (last_epoch == 0 || last_epoch > now_epoch) // never, or a clock that was wrong back then
    return true;
  return now_epoch - last_epoch >= (uint32_t)days * 86400UL;
}

bool pm_slot_due(uint32_t slot_index, uint32_t interval_s, uint32_t pm_period_s)
{
  if (interval_s == 0 || pm_period_s <= interval_s)
    return true;
  uint32_t every = pm_period_s / interval_s;
  return every <= 1 || slot_index % every == 0;
}
