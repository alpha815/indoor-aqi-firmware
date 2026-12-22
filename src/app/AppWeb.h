#pragma once
// Web interface: the device core routes (sys, logs, events, firmware update, reboot) plus
// the indoor node API.
//
//   GET  /api/status          dashboard data: device, network, battery, cycle, sensors (sens),
//                             last point, uplink + cache
//   GET  /api/config          settings (edited copy) as [{key,type,value|set,...}]
//   POST /api/config          form-encoded key=value pairs; saved when all are valid.
//                             Applied after POST /api/reboot.
//   POST /api/config/defaults reset all settings to defaults (saved)
//   POST /api/measure         measure now
//   POST /api/co2/calibrate   ppm (optional, default co2_ref_ppm): SCD41 forced recalibration
//                             (409 until it has measured for 3 min); result in status sens.scd.frc
//   GET  /api/co2             SCD41 state (as sens.scd) + recent readings for the calibration page
//   POST /api/co2/session     start=1|0: calibration session (clears the steadiness history)
//   POST /api/sps/clean       SPS30 fan cleaning (now if measuring, else at its next start)
//   POST /api/bsec/reset      delete the stored BSEC state (IAQ calibration restarts at reboot)
//   POST /api/sensors/power-cycle  power-cycle the sensor rail
//   POST /api/cache/flush     send cached records now
//   POST /api/cache/clear     delete cached records
//   GET  /api/wifi            station, setup hotspot, last scan results, join attempt
//   POST /api/wifi/scan       start a network scan (results in GET /api/wifi)
//   POST /api/wifi/join       ssid, pass: try that network now; saved if it works, else the
//                             device goes back to the current one
//   POST /api/wifi/ap         on=1: keep the setup hotspot on; on=0: automatic
//   POST /api/time            ms=<epoch ms>: set the clock from the browser; with auto=1 only when
//                             it is not set or off by more than APP_CLOCK_DRIFT_MAX_S. NTP
//                             replaces it at its next sync.
//   POST /api/factory-reset   delete the stored settings, restart on firmware defaults (the
//                             offline cache is kept)
// GET / serves the web UI page (AppWebPage.cpp, built from web/).
// Events on /api/events: "status" (same as /api/status, every APP_WEB_STATUS_MS while
// someone listens), "point" (each new point), "log" (each log line).

#include "AppAqiPoint.h"

typedef enum
{
  WEB_OK = 0,
  WEB_ERR_START, // server could not be created
} web_err_t;

web_err_t web_init(void); // after net_init()
void web_run(void);       // from the loop, without the app lock held
void web_point(const aqi_point_t *p); // a new point to announce (app lock held)
