#include <Arduino.h>

#include "AppBatReader.h"
#include "AppEnvCalc.h"
#include "AppLog.h"
#include "AppMeasCycle.h"
#include "AppNet.h"
#include "AppSensors.h"

typedef enum
{
  PH_IDLE,
  PH_PM_WAKE,
  PH_WARMUP,
  PH_SAMPLE,
  PH_WAIT_SLOT,
} phase_t;

static const char *const PHASE_STR[] = {"idle", "pm-wake", "pm-warmup", "pm-sample", "wait-slot"};

static app_cfg_t s_cfg;
static phase_t s_phase;
static uint32_t s_phase_ms;
static uint32_t s_seq;
static bool s_measure_req;

// schedule
static uint32_t s_next_slot_ms;
static uint32_t s_slot_count; // scheduled slots so far (PM schedule while the clock is unknown)
static bool s_next_pm, s_next_clean;

// wall-clock alignment request
static bool s_align_req;
static bool s_aligned; // the schedule follows the wall clock
static uint64_t s_align_epoch_ms;
static uint32_t s_align_at_ms;
static app_cfg_t s_new_cfg; // cycle_apply_config(): taken over when idle
static bool s_new_cfg_req;

// current cycle
static aqi_point_t s_cyc;
static uint32_t s_sample_start_ms;
static bool s_pm_wait_power; // PH_PM_WAKE: SPS30 supply still settling, pm_start() retried
static bool s_pm_clean;      // cleaning asked for this cycle

// output + stats
static aqi_point_t s_point;
static bool s_point_ready;
static uint32_t s_pm_err_cycles;

// ---------------- helpers ----------------

static void set_phase(phase_t p)
{
  s_phase = p;
  s_phase_ms = millis();
}

static uint32_t interval_ms(void)
{
  return s_cfg.interval_s * 1000UL;
}

// Sampling ends just before the slot: it starts this long before it.
static uint32_t sample_lead_ms(void)
{
  return s_cfg.sample_max_s * 1000UL + APP_LEAD_MARGIN_MS;
}

static uint32_t pm_lead_ms(bool clean)
{
  return s_cfg.warmup_s * 1000UL + sample_lead_ms() + (clean ? APP_SPS_CLEAN_S * 1000UL : 0);
}

// Index of the slot at slot_ms: wall-clock based once aligned, so PM slots land on round
// minutes (pm_period_m = 2: :00, :02, ...); else a running count.
static uint32_t slot_index(uint32_t slot_ms)
{
  if (!s_aligned || !net_time_valid())
    return s_slot_count;
  uint64_t epoch_ms = net_epoch_ms() + (int32_t)(slot_ms - millis());
  return (uint32_t)((epoch_ms + interval_ms() / 2) / interval_ms());
}

static void plan_next(void)
{
  s_next_pm = pm_slot_due(slot_index(s_next_slot_ms), s_cfg.interval_s, s_cfg.pm_period_m * 60UL);
  s_next_clean = s_next_pm && pm_clean_due();
}

static uint32_t next_lead_ms(void)
{
  return s_next_pm ? pm_lead_ms(s_next_clean) : 0;
}

// Done with the SPS30 for this cycle: back to sleep, unless the next PM cycle would wake it
// again within APP_PM_MIN_SLEEP_S (very short breaks don't save the fan anything).
static void release_pm_sensor(uint32_t now)
{
  if (!pm_is_on())
    return;
  const int32_t until_next = (int32_t)((s_next_slot_ms - next_lead_ms()) - now);
  if (s_next_pm && until_next < (int32_t)(APP_PM_MIN_SLEEP_S * 1000UL))
  {
    LOGD("sps30", "kept on, next PM cycle in %.1f s", until_next / 1000.0f);
    return;
  }
  pm_stop();
}

// Moves the schedule so slots land on wall-clock multiples of the interval (e.g. hh:mm:00).
static void align_schedule(uint32_t now)
{
  const uint64_t epoch_ms = s_align_epoch_ms + (now - s_align_at_ms);
  const uint32_t prev = s_next_slot_ms;
  s_aligned = true;
  s_align_req = false;
  s_next_slot_ms = now + (interval_ms() - (uint32_t)(epoch_ms % interval_ms()));
  plan_next();
  while ((int32_t)((s_next_slot_ms - next_lead_ms()) - now) < 0) // too close to prepare: take a later one
  {
    s_next_slot_ms += interval_ms();
    plan_next();
  }
  const int32_t shift = (int32_t)(s_next_slot_ms - prev);
  if (shift > 1000 || shift < -1000)
    LOGI("cycle", "aligned to clock, next point in %.1f s%s", (int32_t)(s_next_slot_ms - now) / 1000.0f,
         s_next_pm ? " (with PM)" : "");
}

static void log_config(void)
{
  LOGI("cycle", "point every %lus, PM every %u min (warm-up %lus, %u readings, max %lus), rh flag %.0f %%",
       (unsigned long)s_cfg.interval_s, s_cfg.pm_period_m, (unsigned long)s_cfg.warmup_s, s_cfg.frames,
       (unsigned long)s_cfg.sample_max_s, s_cfg.rh_flag);
}

// New settings, between cycles. The next slot moves with the interval: back onto the clock
// grid when aligned, else one new interval after the previous slot (or as soon as possible).
static void take_new_config(uint32_t now)
{
  const uint32_t old_interval = interval_ms();
  s_cfg = s_new_cfg;
  s_new_cfg_req = false;
  LOGI("cycle", "settings changed");
  log_config();

  if (s_aligned)
  {
    s_align_epoch_ms = net_epoch_ms();
    s_align_at_ms = millis();
    align_schedule(now);
    return;
  }
  s_next_slot_ms = s_next_slot_ms - old_interval + interval_ms();
  plan_next();
  if ((int32_t)((s_next_slot_ms - next_lead_ms()) - now) < 0)
    s_next_slot_ms = now + next_lead_ms();
  LOGI("cycle", "next point in %.1f s", (int32_t)(s_next_slot_ms - now) / 1000.0f);
}

// ---------------- cycle steps ----------------

static void begin_cycle(bool manual, uint32_t now)
{
  bool pm, clean;
  memset(&s_cyc, 0, sizeof(s_cyc));
  s_pm_wait_power = false;
  s_cyc.seq = ++s_seq;
  s_cyc.manual = manual;
  s_cyc.vbat = NAN;
  s_cyc.dp = NAN;

  if (manual)
  {
    s_cyc.slot_ms = now; // point as soon as sampling is done
    pm = true;
    clean = false;
  }
  else
  {
    // Loop stalled past whole intervals: realign instead of emitting a burst of stale cycles.
    const uint32_t late = now - (s_next_slot_ms - next_lead_ms());
    if (late > interval_ms())
    {
      const uint32_t skipped = late / interval_ms();
      s_next_slot_ms += skipped * interval_ms();
      s_slot_count += skipped;
      LOGW("cycle", "late by %lu ms, skipped %lu slot(s)", (unsigned long)late, (unsigned long)skipped);
      plan_next();
    }
    s_cyc.slot_ms = s_next_slot_ms;
    pm = s_next_pm;
    clean = s_next_clean;
    s_next_slot_ms += interval_ms();
    s_slot_count++;
    plan_next();
  }

  if (pm)
    LOGI("cycle", "#%lu start (%s, point in %.1f s, PM%s)", (unsigned long)s_cyc.seq,
         manual ? "manual" : "scheduled", (int32_t)(s_cyc.slot_ms - now) / 1000.0f, clean ? " + fan cleaning" : "");

  if (!pm)
  {
    s_cyc.pm_state = PM_SKIP_SCHED;
    release_pm_sensor(now);
    set_phase(PH_WAIT_SLOT);
    return;
  }
  const sens_err_t e = pm_start(clean);
  if (e == SENS_ERR_NOT_READY)
  {
    LOGI("sps30", "waiting for the supply to settle");
    s_pm_wait_power = true;
    s_pm_clean = clean;
    set_phase(PH_PM_WAKE);
    return;
  }
  if (e != SENS_OK)
  {
    s_cyc.pm_state = PM_ERR;
    set_phase(PH_WAIT_SLOT);
    return;
  }
  set_phase(pm_cleaning() ? PH_PM_WAKE : PH_WARMUP);
}

// PH_PM_WAKE while the SPS30 supply settles. A scheduled point gives up on PM at its slot;
// a manual one waits (its point follows the sample).
static void pm_wait_power(uint32_t now)
{
  if (!s_cyc.manual && (int32_t)(now - s_cyc.slot_ms) >= 0)
  {
    s_pm_wait_power = false;
    LOGW("sps30", "supply not ready by the slot: point without PM");
    s_cyc.pm_state = PM_ERR;
    set_phase(PH_WAIT_SLOT);
    return;
  }
  const sens_err_t e = pm_start(s_pm_clean);
  if (e == SENS_ERR_NOT_READY)
    return;
  s_pm_wait_power = false;
  if (e != SENS_OK)
  {
    s_cyc.pm_state = PM_ERR;
    set_phase(PH_WAIT_SLOT);
    return;
  }
  set_phase(pm_cleaning() ? PH_PM_WAKE : PH_WARMUP);
}

static void end_sampling(uint32_t now)
{
  if (pm_collect_result(&s_cyc.pm, &s_cyc.pm_n) == SENS_OK)
  {
    s_cyc.pm_state = PM_OK;
    if (s_cyc.pm_n < s_cfg.frames)
      LOGW("sps30", "only %u/%u readings within %lu s", s_cyc.pm_n, s_cfg.frames, (unsigned long)s_cfg.sample_max_s);
  }
  else
  {
    s_cyc.pm_state = PM_ERR;
  }
  release_pm_sensor(now);
  set_phase(PH_WAIT_SLOT);
}

static void pm_lost(void)
{
  LOGW("sps30", "sensor off during the measurement (power cycle?)");
  s_cyc.pm_state = PM_ERR;
  set_phase(PH_WAIT_SLOT);
}

// At the slot: take the continuous sensors' results and finish the point.
static void end_cycle(void)
{
  aqi_point_t &p = s_cyc;
  p.co2_ok = co2_take(&p.co2);
  env_take(&p.env, &p.env_ok, &p.iaq_ok);
  if (p.env_ok)
  {
    p.dp = dew_point(p.env.t, p.env.rh);
    p.rh_hi = p.env.rh >= s_cfg.rh_flag;
  }
  p.vbat = battery_read_v();
  if (p.pm_state == PM_ERR)
    s_pm_err_cycles++;

  s_point = p;
  s_point_ready = true;
  set_phase(PH_IDLE);
}

// ---------------- public ----------------

void cycle_init(const app_cfg_t *cfg)
{
  s_cfg = *cfg;
  s_next_slot_ms = millis() + pm_lead_ms(false) + APP_FIRST_CYCLE_DELAY_MS;
  plan_next();
  log_config();
  LOGI("cycle", "first scheduled point in %.0f s", (s_next_slot_ms - millis()) / 1000.0f);
  set_phase(PH_IDLE);
}

void cycle_run(void)
{
  const uint32_t now = millis();

  switch (s_phase)
  {
  case PH_IDLE:
    if (s_new_cfg_req)
      take_new_config(now);
    if (s_align_req)
      align_schedule(now);
    if ((int32_t)(now - (s_next_slot_ms - next_lead_ms())) >= 0)
      begin_cycle(false, now);
    else if (s_measure_req)
    {
      s_measure_req = false;
      begin_cycle(true, now);
    }
    break;

  case PH_PM_WAKE:
    if (s_pm_wait_power)
      pm_wait_power(now);
    else if (!pm_is_on())
      pm_lost();
    else if (!pm_cleaning())
      set_phase(PH_WARMUP);
    break;

  case PH_WARMUP:
    if (!pm_is_on())
      pm_lost();
    else if (pm_ready_ms() >= s_cfg.warmup_s * 1000UL &&
             (int32_t)(now - (s_cyc.slot_ms - sample_lead_ms())) >= 0)
    {
      pm_collect_start();
      s_sample_start_ms = now;
      set_phase(PH_SAMPLE);
    }
    break;

  case PH_SAMPLE:
    if (!pm_is_on() || pm_collected() >= s_cfg.frames || now - s_sample_start_ms >= s_cfg.sample_max_s * 1000UL)
      end_sampling(now);
    break;

  case PH_WAIT_SLOT:
    if ((int32_t)(now - s_cyc.slot_ms) >= 0)
      end_cycle();
    break;
  }
}

bool cycle_take_point(aqi_point_t *out)
{
  if (!s_point_ready)
    return false;
  *out = s_point;
  s_point_ready = false;
  return true;
}

void cycle_request_measure(void)
{
  s_measure_req = true;
}

void cycle_apply_config(const app_cfg_t *cfg)
{
  s_new_cfg = *cfg;
  s_new_cfg_req = true;
}

void cycle_align_to_clock(uint64_t epoch_ms)
{
  s_align_epoch_ms = epoch_ms;
  s_align_at_ms = millis();
  s_align_req = true;
}

bool cycle_active(void)
{
  return s_phase != PH_IDLE;
}

void cycle_status(cycle_status_t *out)
{
  const uint32_t now = millis();
  out->phase = PHASE_STR[s_phase];
  out->phase_ms = now - s_phase_ms;
  out->next_point_ms = (int32_t)(s_next_slot_ms - now);
  out->next_pm = s_next_pm;
  out->next_clean = s_next_clean;
  out->in_cycle = s_phase != PH_IDLE;
  out->manual = out->in_cycle && s_cyc.manual;
  out->point_ms = out->in_cycle ? (int32_t)(s_cyc.slot_ms - now) : 0;
  out->frames = s_phase == PH_SAMPLE ? pm_collected() : (out->in_cycle ? s_cyc.pm_n : 0);
  switch (s_phase)
  {
  case PH_PM_WAKE:
    out->pm = s_pm_wait_power ? "power" : "cleaning";
    break;
  case PH_WARMUP:
  case PH_SAMPLE:
    out->pm = "running";
    break;
  case PH_WAIT_SLOT:
    out->pm = pm_state_str(s_cyc.pm_state);
    break;
  default:
    out->pm = "";
    break;
  }
  out->cycles = s_seq;
  out->pm_err_cycles = s_pm_err_cycles;
}

bool cycle_last_point(aqi_point_t *out)
{
  if (s_point.seq == 0)
    return false;
  *out = s_point;
  return true;
}

void cycle_print_status(void)
{
  const uint32_t now = millis();
  Serial.printf("phase %s for %.1f s, next point in %.1f s%s%s\n", PHASE_STR[s_phase], (now - s_phase_ms) / 1000.0f,
                (int32_t)(s_next_slot_ms - now) / 1000.0f, s_next_pm ? " with PM" : "",
                s_next_clean ? " + fan cleaning" : "");
  Serial.printf("cycles %lu (pm err %lu), clock-aligned %s\n", (unsigned long)s_seq, (unsigned long)s_pm_err_cycles,
                s_aligned ? "yes" : "no");
  if (s_point.seq > 0)
    aqi_point_print(&s_point); // last finished point
}
