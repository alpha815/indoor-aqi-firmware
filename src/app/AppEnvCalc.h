#pragma once
// Hardware-free calculations for the indoor node (host-tested): dew point, averaging, CO2
// stability, SPS30 cleaning and PM slot schedule.

#include <stdbool.h>
#include <stdint.h>

// Dew point in °C (Magnus formula, a = 17.62, b = 243.12 °C).
float dew_point(float t, float rh);

// Running mean of up to ENV_AVG_MAX values per sample.
#define ENV_AVG_MAX 10
typedef struct
{
  double sum[ENV_AVG_MAX];
  uint16_t n;
} env_avg_t;

void env_avg_reset(env_avg_t *a);
void env_avg_add(env_avg_t *a, const float *v, uint8_t count);
// Writes the mean of the first `count` values; false (out untouched) if nothing was added.
bool env_avg_mean(const env_avg_t *a, float *out, uint8_t count);

// Recent CO2 readings, to tell whether the value is steady (forced recalibration readiness).
#define CO2_HIST_MAX 32
typedef struct
{
  uint32_t ms[CO2_HIST_MAX];
  uint16_t ppm[CO2_HIST_MAX];
  uint8_t head; // next write position
  uint8_t n;
} co2_hist_t;

void co2_hist_reset(co2_hist_t *h);
void co2_hist_add(co2_hist_t *h, uint32_t now_ms, uint16_t ppm);
// Readings of the last window_ms: at least min_n of them, max - min <= max_spread.
// spread (if not NULL) gets max - min of that window, or -1 when there are fewer than min_n.
bool co2_hist_stable(const co2_hist_t *h, uint32_t now_ms, uint32_t window_ms, uint8_t min_n, uint16_t max_spread,
                     int32_t *spread);

// SPS30 fan cleaning due: every `days` days (0 = never), counted in wall-clock seconds.
// Not due while the clock is unknown (now_epoch == 0). last_epoch == 0: never cleaned -> due.
bool sps_clean_due(uint32_t now_epoch, uint32_t last_epoch, uint8_t days);

// PM on the slot with this index (slot time / interval, or a running count without a clock):
// every pm_period_s / interval_s-th slot. pm_period_s must be a multiple of interval_s.
bool pm_slot_due(uint32_t slot_index, uint32_t interval_s, uint32_t pm_period_s);
