#include <Arduino.h>
#include <Preferences.h>
#include <Wire.h>
#include <math.h>
#include <time.h>

#include <SensirionErrors.h>
#include <SensirionI2cScd4x.h>
#include <SensirionI2cSps30.h>
#include <bsec2.h>

#include "AppAqiCodec.h"
#include "AppEnvCalc.h"
#include "AppLog.h"
#include "AppSensors.h"
#include "Board.h"

enum
{
  S_SPS,
  S_SCD,
  S_BME,
  S_COUNT
};
static const char *const S_TAG[S_COUNT] = {"sps30", "scd41", "bme680"};
static const char *const S_FAIL_REASON[S_COUNT] = {"sps30 errors", "scd41 errors", "bme680 errors"};

// SPS30 device status register bits
#define SPS_ST_FAN_SPEED (1UL << 21)
#define SPS_ST_LASER (1UL << 5)
#define SPS_ST_FAN (1UL << 4)

static app_cfg_t s_cfg;

// ---------------- rail, bus, recovery ----------------
static bool s_bus_on;
static bool s_power_on;
static uint16_t s_power_cycles;
static const char *s_power_reason = "";
static uint32_t s_power_cycle_ms; // millis() of the last power cycle, 0 = none
static uint8_t s_fail[S_COUNT];   // consecutive failures
static uint32_t s_errors[S_COUNT];
static const char *s_recover_reason; // non-NULL: power cycle wanted
static int8_t s_recover_sensor;      // sensor that asked for it, -1 = request
static bool s_recover_wait_logged;
static bool s_sps_settling; // rail on, SPS30 initialised at s_sps_settle_until
static uint32_t s_sps_settle_until;

// ---------------- SPS30 ----------------
static SensirionI2cSps30 s_sps;
static bool s_sps_present;
static bool s_sps_sleep_ok;  // firmware >= 2.0
static bool s_sps_status_ok; // firmware >= 2.2
static uint8_t s_sps_fw_major, s_sps_fw_minor;
static char s_sps_serial[33];
static bool s_sps_on, s_sps_asleep, s_sps_cleaning;
static uint32_t s_sps_on_since, s_sps_ready_since, s_sps_clean_until;
static bool s_sps_clean_req;
static uint32_t s_sps_last_clean; // epoch
static bool s_collecting, s_drop_next;
static uint32_t s_sps_poll_ms;
static env_avg_t s_pm_avg;
static uint32_t s_sps_readings;
static uint32_t s_sps_status = AQI_SPS_ST_NONE;

// ---------------- SCD41 ----------------
static SensirionI2cScd4x s_scd;
static bool s_scd_present, s_scd_running, s_scd_asc;
static uint8_t s_scd_mode;
static uint64_t s_scd_serial;
static uint32_t s_scd_run_since, s_scd_poll_ms, s_scd_last_ms;
static bool s_scd_have;
static uint16_t s_scd_restarts;
static uint16_t s_scd_co2;
static float s_scd_t, s_scd_rh;
static env_avg_t s_co2_avg; // co2, t, rh since the previous take
static co2_hist_t s_co2_hist;
static float s_scd_pressure = NAN;
static uint32_t s_frc_ts;
static int16_t s_frc_corr;
static uint16_t s_frc_ref;
static const char *s_frc_result = "";
static uint16_t s_frc_req_ppm; // 0 = none
static uint32_t s_cal_session_ms; // millis() at the start of the calibration session, 0 = none
static uint32_t s_cal_dropped;    // points discarded during the current / last session

// ---------------- BME680 / BSEC ----------------
static const uint8_t BSEC_CFG_LP[] = {
#include "config/bme680/bme680_iaq_33v_3s_4d/bsec_iaq.txt"
};
static const uint8_t BSEC_CFG_ULP[] = {
#include "config/bme680/bme680_iaq_33v_300s_4d/bsec_iaq.txt"
};
static bsecSensor BSEC_OUTPUTS[] = {
    BSEC_OUTPUT_IAQ,
    BSEC_OUTPUT_STATIC_IAQ,
    BSEC_OUTPUT_BREATH_VOC_EQUIVALENT,
    BSEC_OUTPUT_RAW_PRESSURE,
    BSEC_OUTPUT_RAW_GAS,
    BSEC_OUTPUT_SENSOR_HEAT_COMPENSATED_TEMPERATURE,
    BSEC_OUTPUT_SENSOR_HEAT_COMPENSATED_HUMIDITY,
    BSEC_OUTPUT_STABILIZATION_STATUS,
    BSEC_OUTPUT_RUN_IN_STATUS,
};

static Bsec2 s_bsec;
static bool s_bme_present, s_bsec_ready;
static uint8_t s_bme_addr;
static uint8_t s_bsec_mode; // running mode, fixed until restart
static uint8_t s_bsec_state[BSEC_MAX_STATE_BLOB_SIZE];
static bool s_bsec_state_valid; // s_bsec_state holds a state for s_bsec_mode
static bool s_bsec_restored;
static int64_t s_bsec_last_ts = -1;
static env_values_t s_env;
static bool s_env_have, s_env_new, s_env_ok, s_env_iaq;
static uint32_t s_env_ms;
static float s_bsec_stab, s_bsec_runin;
static bool s_bsec_saved;
static uint32_t s_bsec_saved_ms;
static bool s_bsec_reset_req, s_bsec_reset_done;
static uint32_t s_bsec_warnings;
static int s_bsec_last_status;

// ---------------- helpers ----------------

static uint32_t epoch_now(void)
{
  time_t t = time(nullptr);
  return t >= (time_t)APP_CLOCK_VALID_EPOCH ? (uint32_t)t : 0;
}

static const char *sens_err_str(int16_t e)
{
  static char buf[64];
  errorToString((uint16_t)e, buf, sizeof(buf));
  return buf;
}

// Counts consecutive failures per sensor; enough of them ask for a power cycle.
static bool track(int s, bool ok, const char *what, const char *detail)
{
  if (ok)
  {
    s_fail[s] = 0;
    if (s_recover_reason && s_recover_sensor == s)
    {
      LOGI(S_TAG[s], "answering again, power cycle no longer needed");
      s_recover_reason = NULL;
    }
    return true;
  }
  s_errors[s]++;
  LOGW(S_TAG[s], "%s failed: %s", what, detail);
  if (++s_fail[s] >= APP_SENS_FAIL_MAX && !s_recover_reason)
  {
    s_recover_reason = S_FAIL_REASON[s];
    s_recover_sensor = (int8_t)s;
    s_recover_wait_logged = false;
  }
  return false;
}

static bool track_sens(int s, int16_t err, const char *what)
{
  return track(s, err == 0, what, err ? sens_err_str(err) : "");
}

static void nvs_put(const char *key, const void *val, size_t len, char type)
{
  Preferences p;
  if (!p.begin(APP_SENS_NVS_NAMESPACE, false))
  {
    LOGE("sens", "NVS not available, %s not saved", key);
    return;
  }
  switch (type)
  {
  case 'u':
    p.putUInt(key, *(const uint32_t *)val);
    break;
  case 's':
    p.putShort(key, *(const int16_t *)val);
    break;
  case 'w':
    p.putUShort(key, *(const uint16_t *)val);
    break;
  case 'c':
    p.putUChar(key, *(const uint8_t *)val);
    break;
  default:
    p.putBytes(key, val, len);
    break;
  }
  p.end();
}

static void nvs_load(void)
{
  Preferences p;
  if (!p.begin(APP_SENS_NVS_NAMESPACE, false))
  {
    LOGE("sens", "NVS not available: no stored sensor state");
    return;
  }
  s_sps_last_clean = p.getUInt("sps_cln", 0);
  s_frc_ts = p.getUInt("frc_ts", 0);
  s_frc_corr = p.getShort("frc_cor", 0);
  s_frc_ref = p.getUShort("frc_ref", 0);
  if (p.getUChar("bsec_md", 0xFF) == s_bsec_mode && p.getBytesLength("bsec_st") == sizeof(s_bsec_state))
    s_bsec_state_valid = p.getBytes("bsec_st", s_bsec_state, sizeof(s_bsec_state)) == sizeof(s_bsec_state);
  p.end();
}

// ---------------- rail and bus ----------------

static void bus_begin(void)
{
  Wire.begin(BOARD_I2C_SDA, BOARD_I2C_SCL, BOARD_I2C_HZ);
  s_bus_on = true;
}

static void bus_end(void)
{
  if (s_bus_on)
    Wire.end();
  s_bus_on = false;
}

// A sensor reset mid-transfer can hold SDA low: clock it out (9 pulses), then a stop condition.
static void bus_clock_out(void)
{
  bus_end();
  pinMode(BOARD_I2C_SDA, INPUT_PULLUP);
  if (digitalRead(BOARD_I2C_SDA) == HIGH)
    return;
  LOGW("sens", "SDA held low, clocking the bus free");
  pinMode(BOARD_I2C_SCL, OUTPUT_OPEN_DRAIN);
  for (int i = 0; i < 9 && digitalRead(BOARD_I2C_SDA) == LOW; i++)
  {
    digitalWrite(BOARD_I2C_SCL, LOW);
    delayMicroseconds(10);
    digitalWrite(BOARD_I2C_SCL, HIGH);
    delayMicroseconds(10);
  }
  pinMode(BOARD_I2C_SDA, OUTPUT_OPEN_DRAIN); // stop: SDA low -> high while SCL is high
  digitalWrite(BOARD_I2C_SDA, LOW);
  delayMicroseconds(10);
  digitalWrite(BOARD_I2C_SDA, HIGH);
  delayMicroseconds(10);
  pinMode(BOARD_I2C_SCL, INPUT);
  pinMode(BOARD_I2C_SDA, INPUT);
}

static void rail(bool on)
{
  digitalWrite(BOARD_POWER_EN, on ? HIGH : LOW);
  s_power_on = on;
}

// Rail off for off_ms, on again, bus restarted. SDA/SCL are held low while the rail is off,
// so the bus doesn't feed the unpowered sensors through their pins. The SPS30 is initialised by
// sensors_run() once the buck-boost has settled (APP_SPS_POWER_SETTLE_MS).
static void power_sequence(uint32_t off_ms)
{
  s_sps_present = false;
  s_sps_on = s_sps_asleep = s_sps_cleaning = s_collecting = false;
  bus_end();
  pinMode(BOARD_I2C_SDA, OUTPUT);
  pinMode(BOARD_I2C_SCL, OUTPUT);
  digitalWrite(BOARD_I2C_SDA, LOW);
  digitalWrite(BOARD_I2C_SCL, LOW);
  rail(false);
  delay(off_ms);
  pinMode(BOARD_I2C_SDA, INPUT);
  pinMode(BOARD_I2C_SCL, INPUT);
  rail(true);
  delay(APP_SENS_POWER_UP_MS);
  bus_begin();
  s_sps_settling = true;
  s_sps_settle_until = millis() + APP_SPS_POWER_SETTLE_MS;
}

// ---------------- BME680 / BSEC ----------------

static void bsec_save(uint32_t now)
{
  if (!s_bsec.getState(s_bsec_state))
  {
    LOGW("bme680", "BSEC state read failed (status %d)", (int)s_bsec.status);
    return;
  }
  s_bsec_state_valid = true;
  nvs_put("bsec_st", s_bsec_state, sizeof(s_bsec_state), 'b');
  nvs_put("bsec_md", &s_bsec_mode, 1, 'c');
  s_bsec_saved = true;
  s_bsec_saved_ms = now;
  LOGI("bme680", "BSEC state saved (accuracy 3)");
}

static void bme_init(void)
{
  s_bme_present = false;
  s_bsec_ready = false;
  s_env_new = false;
  const uint8_t addrs[] = {BOARD_BME680_ADDR, BOARD_BME680_ADDR_ALT};
  for (uint8_t a : addrs)
  {
    if (s_bsec.begin(a, Wire))
    {
      s_bme_present = true;
      s_bme_addr = a;
      break;
    }
  }
  if (!s_bme_present)
  {
    LOGE("bme680", "not detected at 0x%02X or 0x%02X", BOARD_BME680_ADDR, BOARD_BME680_ADDR_ALT);
    return;
  }
  if (!s_bsec.setConfig(s_bsec_mode ? BSEC_CFG_ULP : BSEC_CFG_LP))
  {
    LOGE("bme680", "BSEC config rejected (status %d)", (int)s_bsec.status);
    return;
  }
  s_bsec_restored = false;
  if (s_bsec_state_valid)
  {
    s_bsec_restored = s_bsec.setState(s_bsec_state);
    if (!s_bsec_restored)
      LOGW("bme680", "stored BSEC state not accepted (status %d), calibration starts over", (int)s_bsec.status);
  }
  s_bsec.setTemperatureOffset(s_cfg.t_offset);
  if (!s_bsec.updateSubscription(BSEC_OUTPUTS, ARRAY_LEN(BSEC_OUTPUTS),
                                 s_bsec_mode ? BSEC_SAMPLE_RATE_ULP : BSEC_SAMPLE_RATE_LP))
  {
    LOGE("bme680", "BSEC subscription failed (status %d)", (int)s_bsec.status);
    return;
  }
  s_bsec_ready = true;
  s_bsec_last_ts = -1;
  LOGI("bme680", "0x%02X, BSEC %d.%d.%d.%d, %s mode, state %s", s_bme_addr, s_bsec.version.major,
       s_bsec.version.minor, s_bsec.version.major_bugfix, s_bsec.version.minor_bugfix,
       s_bsec_mode ? "ULP (300 s)" : "LP (3 s)", s_bsec_restored ? "restored" : "new");
}

// Passes the BME680 pressure to the SCD41 when it has moved by APP_CO2_PRESSURE_STEP_HPA.
static void scd_pressure_update(float hpa)
{
  if (!s_scd_running || !(hpa >= 700.0f && hpa <= 1200.0f))
    return;
  if (!isnan(s_scd_pressure) && fabsf(hpa - s_scd_pressure) < APP_CO2_PRESSURE_STEP_HPA)
    return;
  if (track_sens(S_SCD, s_scd.setAmbientPressure((uint32_t)lroundf(hpa * 100.0f)), "set pressure"))
  {
    s_scd_pressure = hpa;
    LOGD("scd41", "pressure compensation %.1f hPa", hpa);
  }
}

static void bme_parse(const bsecOutputs *o, uint32_t now)
{
  uint8_t have = 0; // bits: t, rh, p, gas
  bool iaq = false;
  for (uint8_t i = 0; i < o->nOutputs; i++)
  {
    const bsecData &d = o->output[i];
    switch (d.sensor_id)
    {
    case BSEC_OUTPUT_IAQ:
      s_env.iaq = d.signal;
      s_env.iaq_acc = d.accuracy;
      iaq = true;
      break;
    case BSEC_OUTPUT_STATIC_IAQ:
      s_env.siaq = d.signal;
      break;
    case BSEC_OUTPUT_BREATH_VOC_EQUIVALENT:
      s_env.bvoc = d.signal;
      break;
    case BSEC_OUTPUT_RAW_PRESSURE:
      s_env.p = d.signal > 2000.0f ? d.signal / 100.0f : d.signal; // hPa (Pa from older wrappers)
      have |= 4;
      break;
    case BSEC_OUTPUT_RAW_GAS:
      s_env.gas = d.signal / 1000.0f;
      have |= 8;
      break;
    case BSEC_OUTPUT_SENSOR_HEAT_COMPENSATED_TEMPERATURE:
      s_env.t = d.signal;
      have |= 1;
      break;
    case BSEC_OUTPUT_SENSOR_HEAT_COMPENSATED_HUMIDITY:
      s_env.rh = d.signal;
      have |= 2;
      break;
    case BSEC_OUTPUT_STABILIZATION_STATUS:
      s_bsec_stab = d.signal;
      break;
    case BSEC_OUTPUT_RUN_IN_STATUS:
      s_bsec_runin = d.signal;
      break;
    default:
      break;
    }
  }
  s_env_ok = have == 0x0F;
  s_env_iaq = iaq;
  s_env_new = true;
  s_env_have = true;
  s_env_ms = now;
  LOGD("bme680", "T=%.2f RH=%.1f p=%.1f gas=%.1fk IAQ=%.1f acc=%u", s_env.t, s_env.rh, s_env.p, s_env.gas,
       s_env.iaq, s_env.iaq_acc);

  if (have & 4)
    scd_pressure_update(s_env.p);
  if (iaq && s_env.iaq_acc == 3 && !s_bsec_reset_done &&
      (!s_bsec_saved || now - s_bsec_saved_ms >= APP_BSEC_SAVE_S * 1000UL))
    bsec_save(now);
}

static void bme_poll(uint32_t now)
{
  if (!s_bsec_ready)
    return;
  if (!s_bsec.run())
  {
    const int st = (int)s_bsec.status;
    if (st > 0)
    {
      s_bsec_warnings++;
      if (st != s_bsec_last_status)
        LOGW("bme680", "BSEC warning %d%s", st, st == 100 ? " (call timing violation)" : "");
    }
    else if (st < 0)
    {
      if (st != s_bsec_last_status)
        LOGE("bme680", "BSEC error %d", st);
      s_errors[S_BME]++;
    }
    else
    {
      char detail[24];
      snprintf(detail, sizeof(detail), "bme68x status %d", (int)s_bsec.sensor.checkStatus());
      track(S_BME, false, "measurement", detail);
    }
    s_bsec_last_status = st;
    return;
  }
  s_bsec_last_status = (int)s_bsec.status;
  const bsecOutputs *o = s_bsec.getOutputs();
  if (!o || o->nOutputs == 0 || o->output[0].time_stamp == s_bsec_last_ts)
    return;
  s_bsec_last_ts = o->output[0].time_stamp;
  track(S_BME, true, "", "");
  bme_parse(o, now);
}

// ---------------- SCD41 ----------------

static int16_t scd_start(void)
{
  int16_t e = s_scd_mode ? s_scd.startLowPowerPeriodicMeasurement() : s_scd.startPeriodicMeasurement();
  if (e == 0)
  {
    s_scd_running = true;
    s_scd_run_since = millis();
  }
  return e;
}

static int16_t scd_stop(void)
{
  s_scd_running = false;
  return s_scd.stopPeriodicMeasurement(); // waits 500 ms
}

static void scd_window_reset(void)
{
  env_avg_reset(&s_co2_avg);
  co2_hist_reset(&s_co2_hist);
  s_scd_have = false;
}

// Settings are volatile in the sensor: applied on every init and change (never persisted).
static void scd_configure(void)
{
  s_scd_mode = s_cfg.co2_mode;
  s_scd_asc = s_cfg.co2_asc;
  track_sens(S_SCD, s_scd.setAutomaticSelfCalibrationEnabled(s_scd_asc ? 1 : 0), "set ASC");
  if (!s_bme_present)
    track_sens(S_SCD, s_scd.setSensorAltitude((uint16_t)s_cfg.co2_alt_m), "set altitude");
  s_scd_pressure = NAN;
  if (track_sens(S_SCD, scd_start(), "start"))
    LOGI("scd41", "%s measurement, %s calibration", s_scd_mode ? "low-power periodic (30 s)" : "periodic (5 s)",
         s_scd_asc ? "automatic (ASC)" : "manual (ASC off)");
}

static void scd_init(void)
{
  s_scd_present = false;
  s_scd_running = false;
  scd_window_reset();
  s_scd.begin(Wire, BOARD_SCD41_ADDR);
  s_scd.wakeUp();           // not acknowledged; harmless when awake
  s_scd.stopPeriodicMeasurement(); // in case it is still measuring (500 ms)
  int16_t e = s_scd.getSerialNumber(s_scd_serial);
  if (e)
  {
    LOGE("scd41", "not detected at 0x%02X: %s", BOARD_SCD41_ADDR, sens_err_str(e));
    return;
  }
  s_scd_present = true;
  SCD4xSensorVariant variant;
  if (s_scd.getSensorVariant(variant) == 0 &&
      ((int)variant & (int)SCD4X_SENSOR_VARIANT_MASK) != (int)SCD4X_SENSOR_VARIANT_SCD41)
    LOGW("scd41", "sensor variant 0x%04X, expected an SCD41", (unsigned)variant);
  LOGI("scd41", "serial %012llX", (unsigned long long)s_scd_serial);
  scd_configure();
}

// No reading for APP_CO2_NODATA_S while measuring. The serial number can only be read while the SCD41 is idle:
// if it answers, the sensor has lost its measurement mode (reset, e.g. by a supply dip) and is configured and
// started again. If it does not answer, it is measuring without data, which counts as a failure.
static void scd_check_idle(uint32_t now)
{
  const uint32_t since = s_scd_have && (int32_t)(s_scd_last_ms - s_scd_run_since) > 0 ? s_scd_last_ms : s_scd_run_since;
  if (now - since < APP_CO2_NODATA_S * 1000UL)
    return;
  uint64_t serial = 0;
  if (s_scd.getSerialNumber(serial) == 0)
  {
    s_scd_restarts++;
    LOGW("scd41", "idle without data for %lu s (sensor reset?): restarting measurement (%u since boot)",
         (unsigned long)((now - since) / 1000), s_scd_restarts);
    s_scd_running = false;
    scd_window_reset();
    scd_configure();
    return;
  }
  s_scd_run_since = now; // check again after another APP_CO2_NODATA_S
  track(S_SCD, false, "scd41", "no data while measuring");
}

static void scd_poll(uint32_t now)
{
  if (!s_scd_running || now - s_scd_poll_ms < APP_CO2_POLL_MS)
    return;
  s_scd_poll_ms = now;
  bool ready = false;
  if (!track_sens(S_SCD, s_scd.getDataReadyStatus(ready), "data-ready"))
    return;
  if (!ready)
  {
    scd_check_idle(now);
    return;
  }
  uint16_t co2 = 0;
  float t = NAN, rh = NAN;
  if (!track_sens(S_SCD, s_scd.readMeasurement(co2, t, rh), "read"))
    return;
  if (co2 == 0)
  {
    LOGD("scd41", "reading 0 ppm discarded");
    return;
  }
  s_scd_co2 = co2;
  s_scd_t = t;
  s_scd_rh = rh;
  s_scd_last_ms = now;
  s_scd_have = true;
  const float v[3] = {(float)co2, t, rh};
  env_avg_add(&s_co2_avg, v, 3);
  co2_hist_add(&s_co2_hist, now, co2);
  LOGD("scd41", "%u ppm, %.2f C, %.1f %%", co2, t, rh);
}

static void scd_frc(uint16_t ppm)
{
  if (co2_calibration_check() != SENS_OK)
  {
    s_frc_result = "not-ready";
    LOGW("scd41", "calibration refused: not measuring for %u s yet", APP_CO2_FRC_MIN_RUN_S);
    return;
  }
  LOGI("scd41", "forced recalibration to %u ppm", ppm);
  uint16_t corr = 0xFFFF;
  int16_t e = scd_stop();
  if (e == 0)
    e = s_scd.performForcedRecalibration(ppm, corr); // waits 400 ms
  track_sens(S_SCD, scd_start(), "restart");
  scd_window_reset(); // no point mixes readings from before and after
  s_scd_pressure = NAN;
  if (e)
  {
    s_frc_result = "error";
    track_sens(S_SCD, e, "forced recalibration");
    return;
  }
  if (corr == 0xFFFF)
  {
    s_frc_result = "failed";
    LOGW("scd41", "forced recalibration failed (sensor reports it was not measuring)");
    return;
  }
  s_frc_corr = (int16_t)((int32_t)corr - 0x8000);
  s_frc_ref = ppm;
  s_frc_ts = epoch_now();
  s_frc_result = "ok"; // the session goes on: the node is still in the fresh air until it is ended
  nvs_put("frc_ts", &s_frc_ts, 4, 'u');
  nvs_put("frc_cor", &s_frc_corr, 2, 's');
  nvs_put("frc_ref", &s_frc_ref, 2, 'w');
  LOGI("scd41", "calibrated to %u ppm, correction %+d ppm%s", ppm, s_frc_corr,
       s_frc_ts ? "" : " (clock not set: time not recorded)");
}

// ---------------- SPS30 ----------------

// From sleep: the first wake-up only activates the interface (not acknowledged).
static int16_t sps_wake(void)
{
  s_sps.wakeUp();
  int16_t e = s_sps.wakeUp();
  if (e)
  {
    uint8_t a, b;
    e = s_sps.readFirmwareVersion(a, b); // already awake?
  }
  return e;
}

static void sps_init(void)
{
  s_sps_present = false;
  s_sps_on = s_sps_asleep = s_sps_cleaning = s_collecting = false;
  s_sps.begin(Wire, BOARD_SPS30_ADDR);
  s_sps.wakeUp();
  s_sps.wakeUp();
  s_sps.stopMeasurement(); // in case it is still measuring
  int16_t e = s_sps.readFirmwareVersion(s_sps_fw_major, s_sps_fw_minor);
  if (e)
  {
    LOGE("sps30", "not detected at 0x%02X: %s", BOARD_SPS30_ADDR, sens_err_str(e));
    return;
  }
  s_sps_present = true;
  s_sps_sleep_ok = s_sps_fw_major >= 2;
  s_sps_status_ok = s_sps_fw_major > 2 || (s_sps_fw_major == 2 && s_sps_fw_minor >= 2);

  int8_t sn[32] = {};
  if (s_sps.readSerialNumber(sn, sizeof(sn)) == 0)
  {
    memcpy(s_sps_serial, sn, sizeof(sn));
    s_sps_serial[32] = '\0';
  }
  // Fan cleaning is scheduled by the firmware: the sensor's own interval is switched off.
  // It is stored in the sensor, so it is written only when it differs.
  uint32_t interval = 0;
  if (s_sps.readAutoCleaningInterval(interval) == 0 && interval != 0)
  {
    if (track_sens(S_SPS, s_sps.writeAutoCleaningInterval(0), "disable auto-cleaning"))
      LOGI("sps30", "own auto-cleaning (every %lu s) switched off", (unsigned long)interval);
  }
  LOGI("sps30", "serial %s, firmware %u.%u%s%s", s_sps_serial, s_sps_fw_major, s_sps_fw_minor,
       s_sps_sleep_ok ? "" : ", no sleep mode (< 2.0): idles between samples",
       s_sps_status_ok ? "" : ", no status register (< 2.2)");
  if (s_sps_sleep_ok && track_sens(S_SPS, s_sps.sleep(), "sleep"))
    s_sps_asleep = true;
}

static void sps_clean(uint32_t now)
{
  s_sps_clean_req = false;
  if (!track_sens(S_SPS, s_sps.startFanCleaning(), "fan cleaning"))
    return;
  s_sps_cleaning = true;
  s_sps_clean_until = now + APP_SPS_CLEAN_S * 1000UL;
  s_sps_last_clean = epoch_now();
  if (s_sps_last_clean)
    nvs_put("sps_cln", &s_sps_last_clean, 4, 'u');
  LOGI("sps30", "fan cleaning (%u s)", APP_SPS_CLEAN_S);
}

static void sps_poll(uint32_t now)
{
  if (s_sps_cleaning && (int32_t)(now - s_sps_clean_until) >= 0)
  {
    s_sps_cleaning = false;
    s_sps_ready_since = now;
    LOGD("sps30", "fan cleaning done");
  }
  if (s_sps_clean_req && s_sps_on && !s_sps_cleaning && !s_collecting)
    sps_clean(now);

  if (!s_collecting || s_sps_cleaning || now - s_sps_poll_ms < APP_SPS_POLL_MS)
    return;
  s_sps_poll_ms = now;
  uint16_t ready = 0;
  if (!track_sens(S_SPS, s_sps.readDataReadyFlag(ready), "data-ready") || !ready)
    return;
  float v[PM_VALUE_COUNT];
  if (!track_sens(S_SPS,
                  s_sps.readMeasurementValuesFloat(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9]),
                  "read"))
    return;
  s_sps_readings++;
  if (s_drop_next)
  {
    s_drop_next = false;
    return;
  }
  env_avg_add(&s_pm_avg, v, PM_VALUE_COUNT);
  LOGD("sps30", "reading %u: pm2.5 %.1f ug/m3", s_pm_avg.n, v[1]);
}

// ---------------- recovery ----------------

// SCD41 and BME680 now; the SPS30 when the rail has settled (sensors_run()).
static void init_all(void)
{
  bme_init(); // first: the SCD41 needs to know whether pressure will come from it
  scd_init();
}

static void power_cycle(const char *reason)
{
  LOGW("sens", "power cycle of the sensor rail: %s", reason);
  if (s_bsec_ready && s_bsec.getState(s_bsec_state))
    s_bsec_state_valid = true; // BSEC continues where it was
  bus_clock_out();
  power_sequence(APP_SENS_POWER_OFF_MS);
  s_power_cycles++;
  s_power_cycle_ms = millis();
  if (!s_power_cycle_ms)
    s_power_cycle_ms = 1;
  s_power_reason = reason;
  memset(s_fail, 0, sizeof(s_fail));
  s_recover_reason = NULL;
  init_all();
}

static void recovery_run(uint32_t now)
{
  if (!s_recover_reason)
    return;
  const bool forced = s_recover_sensor < 0;
  const uint32_t since = now - s_power_cycle_ms;
  if (forced || !s_power_cycle_ms || since >= APP_SENS_RESET_MIN_S * 1000UL)
  {
    power_cycle(s_recover_reason);
    return;
  }
  if (!s_recover_wait_logged)
  {
    LOGW("sens", "power cycle wanted (%s), next allowed in %lu s", s_recover_reason,
         (unsigned long)((APP_SENS_RESET_MIN_S * 1000UL - since) / 1000));
    s_recover_wait_logged = true;
  }
}

// ---------------- module ----------------

sens_err_t sensors_init(const app_cfg_t *cfg)
{
  s_cfg = *cfg;
  s_bsec_mode = cfg->bsec_mode;
  pinMode(BOARD_POWER_EN, OUTPUT);
  nvs_load();
  power_sequence(APP_SENS_POWER_OFF_BOOT_MS);
  LOGI("sens", "sensor rail on (SPS30 set up in %u s), I2C sda=%d scl=%d %lu Hz", APP_SPS_POWER_SETTLE_MS / 1000,
       BOARD_I2C_SDA, BOARD_I2C_SCL, (unsigned long)BOARD_I2C_HZ);
  init_all();
  return s_scd_present && s_bme_present ? SENS_OK : SENS_ERR_ABSENT; // SPS30: reported when it is set up
}

void sensors_apply_config(const app_cfg_t *cfg)
{
  const bool scd_change = cfg->co2_mode != s_cfg.co2_mode || cfg->co2_asc != s_cfg.co2_asc ||
                          (!s_bme_present && cfg->co2_alt_m != s_cfg.co2_alt_m);
  const bool offset_change = cfg->t_offset != s_cfg.t_offset;
  if (cfg->bsec_mode != s_bsec_mode)
    LOGI("bme680", "BSEC mode change applies at the next restart");
  s_cfg = *cfg;
  if (offset_change && s_bsec_ready)
  {
    s_bsec.setTemperatureOffset(cfg->t_offset);
    LOGI("bme680", "temperature offset %.2f C", cfg->t_offset);
  }
  if (scd_change && s_scd_present)
  {
    scd_stop();
    scd_window_reset();
    scd_configure();
  }
}

void sensors_run(void)
{
  uint32_t now = millis();
  bme_poll(now); // first: BSEC wants its schedule
  scd_poll(now);
  if (s_sps_settling && (int32_t)(now - s_sps_settle_until) >= 0)
  {
    s_sps_settling = false;
    sps_init();
  }
  sps_poll(now);

  if (s_frc_req_ppm)
  {
    uint16_t ppm = s_frc_req_ppm;
    s_frc_req_ppm = 0;
    scd_frc(ppm);
  }
  if (s_bsec_reset_req)
  {
    s_bsec_reset_req = false;
    Preferences p;
    if (p.begin(APP_SENS_NVS_NAMESPACE, false))
    {
      p.remove("bsec_st");
      p.remove("bsec_md");
      p.end();
    }
    s_bsec_reset_done = true; // nothing saved again before the restart
    LOGW("bme680", "stored BSEC state deleted: IAQ calibration starts over at the next restart");
  }
  if (s_cal_session_ms && millis() - s_cal_session_ms >= APP_CO2_CAL_SESSION_MAX_S * 1000UL)
  {
    s_cal_session_ms = 0;
    LOGI("scd41", "calibration session timed out, %lu point(s) discarded", (unsigned long)s_cal_dropped);
  }
  recovery_run(millis());
}

void sensors_request_power_cycle(void)
{
  s_recover_reason = "requested";
  s_recover_sensor = -1;
}

sens_err_t co2_calibration_check(void)
{
  if (!s_scd_present)
    return SENS_ERR_ABSENT;
  if (!s_scd_running || millis() - s_scd_run_since < APP_CO2_FRC_MIN_RUN_S * 1000UL)
    return SENS_ERR_NOT_READY;
  return SENS_OK;
}

sens_err_t co2_cal_session(bool start)
{
  if (!s_scd_present)
    return SENS_ERR_ABSENT;
  if (!start)
  {
    if (s_cal_session_ms)
      LOGI("scd41", "calibration session ended, %lu point(s) discarded", (unsigned long)s_cal_dropped);
    s_cal_session_ms = 0;
    return SENS_OK;
  }
  const uint32_t now = millis();
  if (!s_cal_session_ms)
    s_cal_dropped = 0;
  s_cal_session_ms = now ? now : 1;
  co2_hist_reset(&s_co2_hist); // steadiness from now on: the air around the sensor has changed
  s_frc_result = "";
  LOGI("scd41", "calibration session started: points are discarded until it ends");
  return SENS_OK;
}

bool co2_cal_session_active(void)
{
  return s_cal_session_ms != 0;
}

void co2_cal_point_dropped(void)
{
  s_cal_dropped++;
}

uint8_t co2_history(uint32_t *age_ms, uint16_t *ppm, uint8_t max)
{
  const uint32_t now = millis();
  const uint8_t n = s_co2_hist.n < max ? s_co2_hist.n : max;
  for (uint8_t i = 0; i < n; i++)
  {
    const uint8_t idx = (uint8_t)((s_co2_hist.head + CO2_HIST_MAX - n + i) % CO2_HIST_MAX);
    age_ms[i] = now - s_co2_hist.ms[idx];
    ppm[i] = s_co2_hist.ppm[idx];
  }
  return n;
}

sens_err_t co2_request_calibration(uint16_t ref_ppm)
{
  sens_err_t e = co2_calibration_check();
  if (e != SENS_OK)
    return e;
  s_frc_req_ppm = ref_ppm;
  s_frc_result = "queued";
  return SENS_OK;
}

void pm_request_clean(void)
{
  s_sps_clean_req = true;
}

void bsec_request_reset(void)
{
  s_bsec_reset_req = true;
}

// ---------------- PM ----------------

// Also true while the rail settles: the SPS30 is expected, pm_start() is not possible yet.
bool pm_present(void)
{
  return s_sps_present || s_sps_settling;
}

bool pm_clean_due(void)
{
  return s_sps_present &&
         (s_sps_clean_req || sps_clean_due(epoch_now(), s_sps_last_clean, s_cfg.sps_clean_d));
}

sens_err_t pm_start(bool clean)
{
  if (s_sps_settling)
    return SENS_ERR_NOT_READY;
  if (!s_sps_present)
    return SENS_ERR_ABSENT;
  const uint32_t now = millis();
  if (!s_sps_on)
  {
    if (s_sps_asleep)
    {
      if (!track_sens(S_SPS, sps_wake(), "wake-up"))
        return SENS_ERR_IO;
      s_sps_asleep = false;
    }
    if (!track_sens(S_SPS, s_sps.startMeasurement(SPS30_OUTPUT_FORMAT_OUTPUT_FORMAT_FLOAT), "start"))
      return SENS_ERR_IO;
    s_sps_on = true;
    s_sps_on_since = s_sps_ready_since = now;
    LOGD("sps30", "measuring");
  }
  if ((clean || s_sps_clean_req) && !s_sps_cleaning)
    sps_clean(now);
  return SENS_OK;
}

void pm_stop(void)
{
  if (!s_sps_on)
    return;
  const uint32_t on_ms = millis() - s_sps_on_since;
  s_collecting = false;
  s_sps_cleaning = false;
  s_sps_on = false;
  if (!track_sens(S_SPS, s_sps.stopMeasurement(), "stop"))
    return;
  if (s_sps_sleep_ok && track_sens(S_SPS, s_sps.sleep(), "sleep"))
    s_sps_asleep = true;
  LOGD("sps30", "%s (measured %.1f s)", s_sps_asleep ? "asleep" : "idle", on_ms / 1000.0f);
}

bool pm_is_on(void)
{
  return s_sps_on;
}

bool pm_cleaning(void)
{
  return s_sps_cleaning;
}

uint32_t pm_ready_ms(void)
{
  return s_sps_on && !s_sps_cleaning ? millis() - s_sps_ready_since : 0;
}

void pm_collect_start(void)
{
  env_avg_reset(&s_pm_avg);
  s_drop_next = true;
  s_collecting = true;
  s_sps_poll_ms = millis();
}

uint16_t pm_collected(void)
{
  return s_pm_avg.n;
}

sens_err_t pm_collect_result(pm_values_t *mean, uint8_t *n)
{
  s_collecting = false;
  *n = (uint8_t)(s_pm_avg.n > 255 ? 255 : s_pm_avg.n);
  float v[PM_VALUE_COUNT];
  if (!s_sps_on || !env_avg_mean(&s_pm_avg, v, PM_VALUE_COUNT))
  {
    LOGW("sps30", "no valid reading%s", s_sps_on ? "" : " (sensor off)");
    return SENS_ERR_NO_DATA;
  }
  *mean = (pm_values_t){v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9]};

  if (s_sps_status_ok)
  {
    uint32_t st = 0;
    if (track_sens(S_SPS, s_sps.readDeviceStatusRegister(st), "status register"))
    {
      s_sps_status = st;
      if (st & SPS_ST_FAN_SPEED)
        LOGW("sps30", "fan speed out of range (warning)");
      if (st & (SPS_ST_FAN | SPS_ST_LASER))
      {
        LOGE("sps30", "%s%s: readings discarded", st & SPS_ST_FAN ? "fan error " : "",
             st & SPS_ST_LASER ? "laser error" : "");
        return SENS_ERR_DEVICE;
      }
    }
  }
  return SENS_OK;
}

// ---------------- CO2 / environment ----------------

bool co2_take(co2_values_t *out)
{
  float v[3];
  const bool ok = s_scd_have && millis() - s_scd_last_ms <= APP_CO2_STALE_S * 1000UL &&
                  env_avg_mean(&s_co2_avg, v, 3);
  if (ok)
  {
    out->co2 = (uint16_t)lroundf(v[0]);
    out->t = v[1];
    out->rh = v[2];
    out->n = (uint8_t)(s_co2_avg.n > 255 ? 255 : s_co2_avg.n);
  }
  env_avg_reset(&s_co2_avg);
  return ok;
}

bool env_take(env_values_t *out, bool *env_ok, bool *iaq_ok)
{
  *env_ok = *iaq_ok = false;
  if (!s_env_new)
    return false;
  s_env_new = false;
  *out = s_env;
  *env_ok = s_env_ok;
  *iaq_ok = s_env_iaq;
  return true;
}

// ---------------- status ----------------

void sensors_status(sens_status_t *o)
{
  const uint32_t now = millis();
  memset(o, 0, sizeof(*o));
  o->power_on = s_power_on;
  o->power_cycles = s_power_cycles;
  o->power_reason = s_power_reason;
  o->power_age_s = s_power_cycle_ms ? (int32_t)((now - s_power_cycle_ms) / 1000) : -1;
  o->power_settling = s_sps_settling;

  o->sps_present = s_sps_present;
  snprintf(o->sps_serial, sizeof(o->sps_serial), "%s", s_sps_serial);
  o->sps_fw_major = s_sps_fw_major;
  o->sps_fw_minor = s_sps_fw_minor;
  o->sps_on = s_sps_on;
  o->sps_cleaning = s_sps_cleaning;
  o->sps_on_ms = s_sps_on ? now - s_sps_on_since : 0;
  o->sps_readings = s_sps_readings;
  o->sps_status = s_sps_status;
  o->sps_last_clean = s_sps_last_clean;
  o->sps_clean_pending = s_sps_clean_req;
  o->sps_errors = s_errors[S_SPS];

  o->scd_present = s_scd_present;
  o->scd_serial = s_scd_serial;
  o->scd_running = s_scd_running;
  o->scd_mode = s_scd_mode;
  o->scd_asc = s_scd_asc;
  o->scd_run_ms = s_scd_running ? now - s_scd_run_since : 0;
  o->scd_have = s_scd_have;
  o->scd_co2 = s_scd_co2;
  o->scd_t = s_scd_t;
  o->scd_rh = s_scd_rh;
  o->scd_age_ms = s_scd_have ? now - s_scd_last_ms : 0;
  o->scd_stable = co2_hist_stable(&s_co2_hist, now, APP_CO2_STABLE_WINDOW_S * 1000UL, APP_CO2_STABLE_MIN_N,
                                  APP_CO2_STABLE_PPM, &o->scd_spread);
  o->scd_pressure = s_scd_pressure;
  o->scd_restarts = s_scd_restarts;
  o->frc_ts = s_frc_ts;
  o->frc_corr = s_frc_corr;
  o->frc_ref = s_frc_ref;
  o->frc_result = s_frc_result;
  o->cal_session_s = s_cal_session_ms ? (int32_t)((now - s_cal_session_ms) / 1000) : -1;
  o->cal_dropped = s_cal_dropped;
  o->scd_errors = s_errors[S_SCD];

  o->bme_present = s_bme_present;
  o->bme_addr = s_bme_addr;
  snprintf(o->bsec_version, sizeof(o->bsec_version), "%d.%d.%d.%d", s_bsec.version.major, s_bsec.version.minor,
           s_bsec.version.major_bugfix, s_bsec.version.minor_bugfix);
  o->bsec_mode = s_bsec_mode;
  o->bsec_have = s_env_have;
  o->bsec_age_ms = s_env_have ? now - s_env_ms : 0;
  o->env = s_env;
  o->bsec_stab = s_bsec_stab;
  o->bsec_runin = s_bsec_runin;
  o->bsec_saved_age_s = s_bsec_saved ? (int32_t)((now - s_bsec_saved_ms) / 1000) : -1;
  o->bsec_state_restored = s_bsec_restored;
  o->bsec_warnings = s_bsec_warnings;
  o->bsec_last_status = s_bsec_last_status;
  o->bme_errors = s_errors[S_BME];
}

void sensors_print_status(void)
{
  sens_status_t s;
  sensors_status(&s);
  Serial.printf("rail %s%s, power cycles %u%s%s\n", s.power_on ? "on" : "OFF", s.power_settling ? " (settling)" : "",
                s.power_cycles, s.power_cycles ? ", last: " : "", s.power_reason);
  if (s.power_settling)
    Serial.println("sps30 waiting for its supply to settle");
  else if (s.sps_present)
    Serial.printf("sps30 fw %u.%u, %s%s, readings %lu, status 0x%08lX, last clean %lu, errors %lu\n", s.sps_fw_major,
                  s.sps_fw_minor, s.sps_on ? "measuring" : "asleep/idle", s.sps_cleaning ? " (cleaning)" : "",
                  (unsigned long)s.sps_readings, (unsigned long)s.sps_status, (unsigned long)s.sps_last_clean,
                  (unsigned long)s.sps_errors);
  else
    Serial.println("sps30 not detected");
  if (s.scd_present)
    Serial.printf("scd41 %s for %lu s, ASC %s, last %u ppm %.1f C %.1f %% (%lu s ago), %s (spread %ld), "
                  "pressure %.1f hPa, FRC %s (%+d ppm @ %u, ts %lu), restarts %u, errors %lu\n",
                  s.scd_mode ? "low-power" : "periodic", (unsigned long)(s.scd_run_ms / 1000), s.scd_asc ? "on" : "off",
                  s.scd_co2, s.scd_t, s.scd_rh, (unsigned long)(s.scd_age_ms / 1000),
                  s.scd_stable ? "stable" : "not stable", (long)s.scd_spread, s.scd_pressure, s.frc_result,
                  s.frc_corr, s.frc_ref, (unsigned long)s.frc_ts, s.scd_restarts, (unsigned long)s.scd_errors);
  else
    Serial.println("scd41 not detected");
  if (s.bme_present)
    Serial.printf("bme680 0x%02X BSEC %s %s, IAQ %.1f acc %u, stab %.0f run-in %.0f, state %s, saved %ld s ago, "
                  "warnings %lu, errors %lu\n",
                  s.bme_addr, s.bsec_version, s.bsec_mode ? "ULP" : "LP", s.env.iaq, s.env.iaq_acc, s.bsec_stab,
                  s.bsec_runin, s.bsec_state_restored ? "restored" : "new", (long)s.bsec_saved_age_s,
                  (unsigned long)s.bsec_warnings, (unsigned long)s.bme_errors);
  else
    Serial.println("bme680 not detected");
}
