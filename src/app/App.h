#pragma once
// Application entry: loads settings, brings up the status LED, sensors, battery reader,
// network, uplink, measurement cycle and web server, and runs them with the serial console.
//
// App state belongs to the loop task. app_run() holds the app lock while it works; code in
// other tasks (web handlers) must hold it too before calling into app modules.

#include <stdbool.h>
#include <stdint.h>

typedef enum
{
  APP_OK = 0,
  APP_ERR_CFG,    // settings not loadable or corrected (running on defaults / clamped values)
  APP_ERR_SENSOR, // a sensor was not detected (its fields are left out of the points)
  APP_ERR_UPLINK, // cache, InfluxDB URL or uplink task problem (see log)
  APP_ERR_WEB,    // web server not started
} app_err_t;

app_err_t app_init(void); // the app keeps running whatever this returns
void app_run(void);

bool app_lock(uint32_t timeout_ms); // false: timed out
void app_unlock(void);

void app_request_measure(void); // run a cycle now (queued if one is running)
// Factory reset: deletes the stored settings, then restarts on the firmware defaults. The
// offline cache is kept (it is data, not configuration). Carried out by app_run().
void app_request_factory_reset(void);
const char *app_update_state(void); // firmware update check: none / pending / confirmed
void app_print_status(void);
