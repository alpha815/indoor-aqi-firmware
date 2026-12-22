#pragma once
// Sensor management: the switched sensor rail, the I2C bus and the three sensors.
//
// SCD41 (CO2) and BME680 (BSEC) run continuously on their own clocks; sensors_run() polls them
// and keeps their latest results. co2_take() / env_take() hand them to the measurement cycle.
// SPS30 (PM) is driven by the cycle: pm_start() wakes it (fan cleaning first when asked),
// pm_collect_*() averages readings, pm_stop() puts it back to sleep.
//
// After the rail is switched on, the SPS30 is left alone for APP_SPS_POWER_SETTLE_MS while the
// buck-boost settles; sensors_run() initialises it then (not blocking).
//
// A sensor that fails APP_SENS_FAIL_MAX operations in a row triggers a power cycle of the
// rail (at most one per APP_SENS_RESET_MIN_S). BSEC keeps its RAM state across it.
//
// Loop task only, or with the app lock held. Requests (calibration, cleaning, power cycle,
// BSEC reset) are carried out by sensors_run(), because they block for up to ~2 s.

#include <stdbool.h>
#include <stdint.h>
#include "AppAqiPoint.h"
#include "AppDefault.h"

typedef enum
{
  SENS_OK = 0,
  SENS_ERR_ABSENT,    // sensor not detected
  SENS_ERR_IO,        // I2C / CRC error
  SENS_ERR_NO_DATA,   // no valid reading collected
  SENS_ERR_DEVICE,    // sensor reports a fault (SPS30 fan / laser error)
  SENS_ERR_NOT_READY, // precondition not met (calibration: not measuring long enough)
  SENS_ERR_FAILED,    // the sensor refused the command (calibration failed)
} sens_err_t;

typedef struct
{
  // rail
  bool power_on;
  bool power_settling;      // rail on, SPS30 not initialised yet (APP_SPS_POWER_SETTLE_MS)
  uint16_t power_cycles;    // since boot (boot power-up not counted)
  const char *power_reason; // last power cycle, "" if none
  int32_t power_age_s;      // since the last power cycle, -1 = none

  // SPS30
  bool sps_present;
  char sps_serial[33];
  uint8_t sps_fw_major, sps_fw_minor;
  bool sps_on;            // measuring
  bool sps_cleaning;      // fan cleaning running
  uint32_t sps_on_ms;     // measuring for
  uint32_t sps_readings;  // since boot
  uint32_t sps_status;    // device status register, 0xFFFFFFFF = not available
  uint32_t sps_last_clean; // epoch, 0 = unknown
  bool sps_clean_pending;
  uint32_t sps_errors;

  // SCD41
  bool scd_present;
  uint64_t scd_serial;
  bool scd_running;
  uint8_t scd_mode; // 0 periodic, 1 low-power periodic
  bool scd_asc;
  uint32_t scd_run_ms; // measuring since start / last mode change
  bool scd_have;       // a reading is available
  uint16_t scd_co2;
  float scd_t, scd_rh;
  uint32_t scd_age_ms; // of the last reading
  bool scd_stable;
  int32_t scd_spread;  // ppm over the stability window, -1 = too few readings
  float scd_pressure;  // hPa last passed to the sensor, NAN = none
  uint16_t scd_restarts; // found idle (reset, e.g. by a supply dip) and restarted, since boot
  uint32_t frc_ts;     // epoch of the last forced recalibration, 0 = never
  int16_t frc_corr;    // ppm
  uint16_t frc_ref;    // ppm
  const char *frc_result; // "", "queued", "ok", "not-ready", "failed", "error"
  int32_t cal_session_s;  // calibration session running for, -1 = none
  uint32_t cal_dropped;   // points discarded during the current / last session
  uint32_t scd_errors;

  // BME680 / BSEC
  bool bme_present;
  uint8_t bme_addr;
  char bsec_version[16];
  uint8_t bsec_mode; // running mode: 0 LP, 1 ULP
  bool bsec_have;    // an output is available
  uint32_t bsec_age_ms;
  env_values_t env; // latest output
  float bsec_stab, bsec_runin;
  int32_t bsec_saved_age_s; // since the state was last saved, -1 = not this boot
  bool bsec_state_restored;
  uint32_t bsec_warnings; // BSEC warnings (timing violations included)
  int bsec_last_status;
  uint32_t bme_errors;
} sens_status_t;

sens_err_t sensors_init(const app_cfg_t *cfg); // SENS_ERR_ABSENT if any sensor is missing (others still work)
void sensors_apply_config(const app_cfg_t *cfg); // CO2 mode/ASC, t_offset, cleaning (bsec_mode: at restart)
void sensors_run(void);
void sensors_status(sens_status_t *out);
void sensors_print_status(void);

// Requests, carried out by sensors_run().
void sensors_request_power_cycle(void);   // ignores the rate limit
sens_err_t co2_calibration_check(void);   // SENS_OK if a forced recalibration can run now
sens_err_t co2_request_calibration(uint16_t ref_ppm); // check, then queue
// Calibration session (web page): start clears the CO2 history, so steadiness is judged on
// readings taken after the node was moved to fresh air. While it runs, points are discarded
// (never uploaded or cached): they describe the calibration spot, not the room. Ends on stop
// (the page's "Done" once the node is back in place, or "Cancel") or after
// APP_CO2_CAL_SESSION_MAX_S; a forced recalibration does not end it.
sens_err_t co2_cal_session(bool start); // SENS_ERR_ABSENT without SCD41
bool co2_cal_session_active(void);
void co2_cal_point_dropped(void); // counts a point discarded because of the session
// Recent CO2 readings (up to CO2_HIST_MAX), oldest first: age in ms and ppm. Returns the count.
uint8_t co2_history(uint32_t *age_ms, uint16_t *ppm, uint8_t max);
void pm_request_clean(void); // now if the SPS30 is measuring and not sampling, else at its next start
void bsec_request_reset(void); // delete the stored BSEC state (calibration starts over at the next boot)

// PM (SPS30)
bool pm_present(void);
bool pm_clean_due(void); // by schedule (sps_clean_d) or request
sens_err_t pm_start(bool clean);
void pm_stop(void);
bool pm_is_on(void);
bool pm_cleaning(void);
uint32_t pm_ready_ms(void); // measuring time after start / end of cleaning; 0 while off or cleaning
void pm_collect_start(void); // averages the readings that follow (the first is dropped)
uint16_t pm_collected(void);
sens_err_t pm_collect_result(pm_values_t *mean, uint8_t *n);

// CO2 (SCD41): mean of the readings since the previous take; false if none within APP_CO2_STALE_S.
bool co2_take(co2_values_t *out);

// Environment (BSEC): true if a new output arrived since the previous take. env_ok: t, rh, p and
// gas are in it; iaq_ok: iaq, siaq, bvoc and iaq_acc are.
bool env_take(env_values_t *out, bool *env_ok, bool *iaq_ok);
