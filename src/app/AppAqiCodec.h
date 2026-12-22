#pragma once
// Compact binary records for the offline cache, and their InfluxDB line-protocol form.
// No hardware access (host-testable). Little-endian.
//
// indoor air, type 3 (30 B, or 50 B with the PM block):
//   [0] type  [1..4] ts (u32, epoch s)
//   [5] flags: b0 manual, b1 rh_hi, b2 env valid, b3 iaq valid, b4 co2 valid, b5 PM block present
//   [6] b0-1 pm_state, b4-5 iaq_acc   [7] pm_n
//   [8] t x100 (i16)  [10] rh x100  [12] vbat mV (0 = none)  [14] p x10 hPa  [16] gas x10 kOhm
//   [18] iaq x10  [20] siaq x10  [22] bvoc x100 ppm  [24] co2 ppm  [26] t_co2 x100 (i16)
//   [28] rh_co2 x100
//   PM block: [30] pm1, pm25, pm4, pm10 x10 (u16 each)  [38] nc05, nc1, nc25, nc4, nc10 x10
//             [48] tps x1000
// indoor health, type 4 (37 B):
//   [0] type  [1..4] ts  [5] rssi (i8)  then u32: heap, heap_min, uptime_s, cache_records, boot,
//   sps_st (0xFFFFFFFF = none); [30] sens_rst (u16)  [32] co2_cal (u32 epoch, 0 = never)
//   [36] flags: b0 co2_asc
// Types 1 and 2 are the outdoor monitor's layouts; they are not decoded here.
//
// Lines: air,dev=..,loc=..,hw=.. <fields> <ts>   health,dev=..,loc=..,hw=.. <fields> <ts>

#include <stddef.h>
#include <stdint.h>
#include "AppAqiPoint.h"

enum
{
  AQI_REC_AIR = 3,
  AQI_REC_HEALTH = 4,
  AQI_REC_MAX = 64, // buffer size that holds any record
};

#define AQI_SPS_ST_NONE 0xFFFFFFFFUL

typedef struct
{
  uint32_t ts;
  int8_t rssi;
  uint32_t heap;
  uint32_t heap_min;
  uint32_t uptime_s;
  uint32_t cache_records;
  uint32_t boot;
  uint32_t sps_st;   // SPS30 status register, AQI_SPS_ST_NONE = not available
  uint16_t sens_rst; // sensor power cycles since boot
  uint32_t co2_cal;  // epoch of the last forced recalibration, 0 = never
  bool co2_asc;
} aqi_health_t;

typedef struct
{
  const char *dev;
  const char *loc;
  const char *hw;
  const char *fw;
} aqi_tags_t;

// Return the record length, 0 if cap is too small.
size_t aqi_encode_air(const aqi_point_t *p, uint32_t ts, uint8_t *out, size_t cap);
size_t aqi_encode_health(const aqi_health_t *h, uint8_t *out, size_t cap);

// Writes one '\n'-terminated line. Returns its length, 0 if the record is invalid or cap too small.
size_t aqi_record_to_line(const uint8_t *rec, size_t len, const aqi_tags_t *tags, char *out, size_t cap);
