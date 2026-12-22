#pragma once
// Measurement cycle.
//
// One point per slot (interval_s, clock-aligned). The SCD41 and BSEC run on their own clocks;
// at the slot their results are taken (CO2 mean since the previous point, newest BSEC output).
// PM slots (every pm_period_m minutes) also run the SPS30, lead = warmup_s + sample_max_s +
// APP_LEAD_MARGIN_MS (+ APP_SPS_CLEAN_S when fan cleaning is due) before the slot:
//   pm-wake    SPS30 wake, start measuring, fan cleaning first if due
//   pm-warmup  until it has measured warmup_s (and sampling would end just before the slot)
//   pm-sample  drop the first reading, average `frames` readings (give up after sample_max_s)
//   wait-slot  SPS30 back to sleep unless the next PM slot is close; at the slot: point
// Manual cycles run the same sequence immediately and don't shift the schedule.
// Nothing blocks: call cycle_run() as often as possible (after sensors_run()).

#include <stdbool.h>
#include <stdint.h>
#include "AppDefault.h"
#include "AppAqiPoint.h"

void cycle_init(const app_cfg_t *cfg); // cfg must already be validated
// New (validated) settings: taken over once the running cycle has finished.
void cycle_apply_config(const app_cfg_t *cfg);
void cycle_run(void);

bool cycle_take_point(aqi_point_t *out); // true once per finished cycle
void cycle_request_measure(void);        // run a cycle now (queued if one is running)
// Align scheduled slots to wall-clock multiples of interval_s. Applied when the cycle is idle.
void cycle_align_to_clock(uint64_t epoch_ms);
bool cycle_active(void); // a cycle is in progress

typedef struct
{
  const char *phase;
  uint32_t phase_ms;     // time in the current phase
  int32_t next_point_ms; // until the next scheduled slot (during a cycle: the one after it)
  bool next_pm;          // the next scheduled slot measures PM
  bool next_clean;       // ... with fan cleaning first
  bool in_cycle;         // a measurement is running (fields below describe it)
  bool manual;
  int32_t point_ms; // until this cycle's point is taken
  const char *pm;   // power (supply settling) / running / cleaning / ok / skip_sched / err
  uint16_t frames;  // PM readings collected so far
  uint32_t cycles;
  uint32_t pm_err_cycles;
} cycle_status_t;

void cycle_status(cycle_status_t *out);
bool cycle_last_point(aqi_point_t *out); // false before the first point
void cycle_print_status(void);
