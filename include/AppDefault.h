#pragma once
// Application configuration: settings struct, default values and fixed tuning constants.

#include <stdint.h>

// Wi-Fi / InfluxDB credentials: include/Secrets.h (git-ignored, see Secrets.example.h).
#if __has_include("Secrets.h")
#include "Secrets.h"
#else
#define SECRET_WIFI_SSID ""
#define SECRET_WIFI_PASS ""
#define SECRET_INFLUX_URL ""
#define SECRET_INFLUX_ORG ""
#define SECRET_INFLUX_BUCKET ""
#define SECRET_INFLUX_TOKEN ""
#endif

// ---------------- Defaults: measurement cycle ----------------
#define APP_DEF_INTERVAL_S 60   // one point per interval (clock-aligned)
#define APP_DEF_PM_PERIOD_M 2   // SPS30 measurement every N minutes (clock-aligned)
#define APP_DEF_WARMUP_S 30     // SPS30 start-up before readings are used (datasheet: 8-30 s)
#define APP_DEF_FRAMES 10       // SPS30 readings averaged per point (after dropping the first)
#define APP_DEF_SAMPLE_MAX_S 15 // give up sampling after this long (a reading every 1 s)
#define APP_DEF_RH_FLAG 80.0f   // points at or above this get rh_hi
// The SPS30 sleeps after each measurement, unless the next one would wake it again within
// this time: such short breaks save the fan and laser almost nothing.
#define APP_PM_MIN_SLEEP_S 30

// ---------------- Defaults: sensors ----------------
#define APP_DEF_SPS_CLEAN_D 7   // SPS30 fan cleaning every N days (0 = never)
#define APP_DEF_BSEC_MODE 0     // 0 = LP (3 s), 1 = ULP (300 s); applied at restart
// Enclosure and gas-heater warming subtracted from the BME680 temperature, °C (BSEC also corrects
// the humidity for it). 6.0: the BME680 read 5.9-6.0 °C above the SCD41 on the first board.
#define APP_DEF_T_OFFSET 6.0f
#define APP_DEF_CO2_MODE 1      // 0 = periodic (5 s), 1 = low-power periodic (30 s)
#define APP_DEF_CO2_ASC 0       // 0 = manual calibration (FRC), 1 = automatic self-calibration
#define APP_DEF_CO2_REF_PPM 420 // reference CO2 for manual calibration (outdoor air)
#define APP_DEF_CO2_ALT_M 0     // altitude for CO2 compensation, used only without a BME680

// ---------------- Setting limits ----------------
// A new value outside these is refused; a stored one (older firmware) is clamped at boot.
// Also: warmup_s + sample_max_s + APP_LEAD_MARGIN_MS (+ APP_SPS_CLEAN_S with cleaning on)
// must be shorter than interval_s, and pm_period_m * 60 must be a multiple of interval_s.
#define APP_MIN_INTERVAL_S 60
#define APP_MAX_INTERVAL_S 300
#define APP_MIN_PM_PERIOD_M 1
#define APP_MAX_PM_PERIOD_M 5
#define APP_MIN_WARMUP_S 0
#define APP_MAX_WARMUP_S 120
#define APP_MIN_FRAMES 1
#define APP_MAX_FRAMES 60
#define APP_MIN_SAMPLE_MAX_S 3
#define APP_MAX_SAMPLE_MAX_S 120
#define APP_MIN_RH 0.0f // %
#define APP_MAX_RH 100.0f
#define APP_MIN_SPS_CLEAN_D 0
#define APP_MAX_SPS_CLEAN_D 30
#define APP_MIN_T_OFFSET -10.0f
#define APP_MAX_T_OFFSET 10.0f
#define APP_MIN_CO2_REF_PPM 400 // SCD41 forced recalibration range
#define APP_MAX_CO2_REF_PPM 2000
#define APP_MIN_CO2_ALT_M 0
#define APP_MAX_CO2_ALT_M 3000

// ---------------- Fixed tuning: cycle ----------------
#define APP_LEAD_MARGIN_MS 1000       // PM cycle starts warmup + sample_max + this before its slot
#define APP_FIRST_CYCLE_DELAY_MS 2000 // extra delay before the first scheduled cycle after boot
#define APP_VBAT_SAMPLES 16           // ADC samples averaged per battery reading
#define APP_SERIAL_BAUD 115200
#define APP_LOOP_DELAY_MS 5 // loop() yield; all app timing is millis()-based

// ---------------- Fixed tuning: sensors ----------------
#define APP_SENS_POWER_OFF_BOOT_MS 200 // rail off at boot, so the sensors always start clean
#define APP_SENS_POWER_OFF_MS 1000     // rail off during a recovery power cycle
#define APP_SENS_POWER_UP_MS 1000      // after switching on (SCD41 30 ms, BME680 2 ms; margin for the rail)
#define APP_SPS_POWER_SETTLE_MS 10000  // after switching on: the buck-boost settles before the SPS30 is used
#define APP_SENS_FAIL_MAX 3            // consecutive failed operations of one sensor -> power cycle
#define APP_SENS_RESET_MIN_S 600       // at most one automatic power cycle per this long
#define APP_SPS_POLL_MS 200            // SPS30 data-ready poll while sampling
#define APP_SPS_CLEAN_S 12             // fan cleaning (about 10 s) plus margin
#define APP_CO2_POLL_MS 1000           // SCD41 data-ready poll
#define APP_CO2_STALE_S 40             // a point needs a CO2 reading this recent
#define APP_CO2_NODATA_S 70            // no reading this long while measuring: check whether the SCD41 is idle
#define APP_CO2_FRC_MIN_RUN_S 180      // forced recalibration needs this long of measuring
#define APP_CO2_PRESSURE_STEP_HPA 1.0f // pressure compensation is updated on this much change
#define APP_CO2_STABLE_WINDOW_S 120    // "stable": readings of this window...
#define APP_CO2_STABLE_MIN_N 4         // ...at least this many...
#define APP_CO2_STABLE_PPM 20          // ...within this spread
#define APP_CO2_CAL_SESSION_MAX_S 3600 // a calibration session (web page) ends by itself after this long
#define APP_BSEC_SAVE_S (6 * 3600)     // BSEC state saved this often while accuracy is 3
#define APP_SENS_NVS_NAMESPACE "sens"  // sensor calibration state (kept across factory reset)

// ---------------- Network / time ----------------
#define APP_DEF_NTP_SERVER "pool.ntp.org"
#define APP_NTP_FALLBACK "time.cloudflare.com"
#define APP_DEF_LOC "indoor"               // InfluxDB `loc` tag
#define APP_HOSTNAME_PREFIX "iaq-"       // + last 6 hex digits of the MAC (mDNS name)
#define APP_AP_SSID_PREFIX "AQI-"        // setup hotspot: AQI-<loc>-<last 6 hex digits of the MAC>
#define APP_DEF_AP_PASS "iaq-setup"      // setup hotspot password (8 to 63 characters)
#define APP_DEF_AP_FALLBACK_S 120        // start the setup hotspot after Wi-Fi is down this long
#define APP_MIN_AP_FALLBACK_S 30
#define APP_MAX_AP_FALLBACK_S 1800
#define APP_WIFI_RETRY_S 30              // reconnect attempt interval while down
#define APP_WIFI_RETRY_AP_CLIENTS_S 180  // ...while the setup hotspot has a device connected
#define APP_AP_CLOSE_DELAY_S 60          // hotspot stays this long after the station connects
#define APP_WIFI_JOIN_TIMEOUT_S 25       // web "join network": give up after this long
#define APP_WIFI_SCAN_MAX 20             // networks kept from a scan (strongest per name)
#define APP_CLOCK_VALID_EPOCH 1704067200 // 2024-01-01: anything earlier means "not set"
#define APP_NTP_SYNC_S 3600              // NTP re-sync interval (runs on its own, no browser needed)
#define APP_CLOCK_DRIFT_MAX_S 30         // browser time is taken only when the clock is off by more

// ---------------- Uplink / InfluxDB ----------------
#define APP_FW_VERSION "0.2.0"
#define APP_HW_MODEL "sps-co2-bme" // InfluxDB `hw` tag
#define APP_INFLUX_TIMEOUT_MS 4000
#define APP_HEALTH_EVERY_N 5          // health point every N air points
#define APP_UNSYNCED_MAX 120          // points held in RAM until the clock is set (oldest dropped)
#define APP_UPLINK_QUEUE_LEN 16
#define APP_UPLINK_TASK_STACK 8192
#define APP_UPLINK_TASK_PRIO 1
#define APP_UPLINK_TASK_CORE 0
#define APP_UPLINK_BATCH_RECORDS 100  // cache drain: records per POST
#define APP_UPLINK_BATCH_BYTES 8192   // cache drain: max POST body
#define APP_UPLINK_BACKOFF_MIN_S 5    // retry backoff after a failed write, doubles per failure
#define APP_UPLINK_BACKOFF_MAX_S 300
#define APP_UPLINK_CFG_RETRY_S 60     // retry interval after 401/403/404 (token/org/bucket wrong)

// ---------------- Offline cache ----------------
#define APP_FS_BASE "/littlefs"
#define APP_CACHE_DIR "/littlefs/cache"
#define APP_CACHE_KB 1024    // ~12 days at 1 point/min; keep ~128 KB of the fs partition free
#define APP_CACHE_SEG_KB 32  // segment file size

// ---------------- Web server / logs / firmware update ----------------
#define APP_WEB_PORT 80
#define APP_WEB_LOCK_MS 500      // a web request waits this long for the app loop, else 503 busy
#define APP_WEB_JSON_CAP 4096    // status / config response buffer
#define APP_WEB_STATUS_MS 2000   // "status" event period while a browser is listening
#define APP_WEB_LOG_BURST 20     // log events pushed per loop pass
#define APP_REBOOT_DELAY_MS 1000 // lets the HTTP response go out before a requested reboot
#define APP_LOG_LINES 100        // log lines kept in RAM for the web view
#define APP_LOG_LINE_LEN 128     // longer lines are truncated there (not on serial)
#define APP_OTA_CONFIRM_S 30     // updated firmware: Wi-Fi up this long without a reset -> keep it
#define APP_OTA_GIVEUP_S 600     // not confirmed this long after boot -> back to the previous one

// ---------------- Settings ----------------
#define APP_NVS_NAMESPACE "iaq"
#define APP_CFG_VERSION 1 // bump when app_cfg_t or net_cfg_t layout changes (stored copies reset)

typedef struct
{
  // cycle
  uint32_t interval_s;
  uint8_t pm_period_m;
  uint32_t warmup_s;
  uint8_t frames;
  uint32_t sample_max_s;
  float rh_flag;
  // sensors
  uint8_t sps_clean_d;
  uint8_t bsec_mode;
  float t_offset;
  uint8_t co2_mode;
  uint8_t co2_asc;
  uint32_t co2_ref_ppm;
  uint32_t co2_alt_m;
} app_cfg_t;

typedef struct
{
  char wifi_ssid[33];
  char wifi_pass[65];
  char ifx_url[96]; // http://host:port
  char ifx_org[48];
  char ifx_bucket[48];
  char ifx_token[128];
  char ntp_server[64];
  char loc[32];
  // Added after the first layout: older stored copies are read up to here, the rest keeps its
  // defaults (see config_init). Add new fields at the end only.
  char ap_pass[64];
  uint32_t ap_fallback_s;
} net_cfg_t;

// Defaults: APP_DEF_* and Secrets.h. Defined in AppConfig.cpp.
extern const app_cfg_t APP_CFG_DEFAULT;
extern const net_cfg_t NET_CFG_DEFAULT;
