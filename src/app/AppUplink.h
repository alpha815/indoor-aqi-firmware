#pragma once
// Data delivery: points -> binary records -> InfluxDB, with the offline cache on flash.
//
// - Points finished before the clock is set are held in RAM (APP_UNSYNCED_MAX, oldest dropped)
//   and timestamped once it is; a reboot before that loses them.
// - Every APP_HEALTH_EVERY_N air points a health point (rssi, heap, uptime, cache, boot, sensor
//   status: SPS30 status register, sensor power cycles, CO2 calibration) is added.
// - Delivery itself (live write, cache on failure, drain) runs in the Uplink task.

#include <stdbool.h>
#include "AppAqiPoint.h"
#include "AppDefault.h"

typedef enum
{
  UPL_OK = 0,
  UPL_ERR_FS,   // LittleFS / cache not usable: points are lost while the DB is unreachable
  UPL_ERR_URL,  // InfluxDB URL invalid: everything goes to the cache
  UPL_ERR_TASK, // uplink task or buffers could not be created
} upl_err_t;

typedef struct
{
  uint32_t sent_live;
  uint32_t sent_cached;
  uint32_t to_cache;
  uint32_t dropped;
  uint32_t write_errors;
  const char *last_result; // ok / retry / config-error / bad-data, "" before the first write
  int last_status;         // HTTP status or negative client error
  char last_message[96];
  int32_t last_ok_age_ms; // -1 = never
  uint32_t last_duration_ms;
  uint32_t retry_in_ms;
  bool cache_ok;
  uint32_t cache_records;
  uint32_t cache_bytes;
  uint32_t cache_capacity;
  uint32_t cache_dropped_full;
  uint32_t cache_dropped_corrupt;
  uint16_t held; // waiting for the clock
} upl_status_t;

upl_err_t uplink_init(const net_cfg_t *cfg, const char *dev_id); // cfg/dev_id must stay valid
void uplink_run(void);
void uplink_submit(const aqi_point_t *p);
void uplink_flush(void);       // drain the cache now, ignoring backoff
void uplink_cache_clear(void); // delete all cached records
void uplink_status(upl_status_t *out);
void uplink_print_status(void);
