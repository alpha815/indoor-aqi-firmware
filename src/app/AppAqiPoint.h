#pragma once
// Result of one measurement cycle (one point).

#include <stdbool.h>
#include <stdint.h>

typedef enum
{
  PM_OK = 0,         // averaged SPS30 readings available
  PM_SKIP_SCHED = 1, // not a PM slot (pm_period_m)
  PM_ERR = 2,        // SPS30 ran but gave no valid data, or reported a fan / laser error
} pm_state_t;

// SPS30 means. Mass µg/m³, number concentration #/cm³ (particles up to the size), size µm.
typedef struct
{
  float mc1, mc25, mc4, mc10;
  float nc05, nc1, nc25, nc4, nc10;
  float tps;
} pm_values_t;
#define PM_VALUE_COUNT 10 // floats in pm_values_t, in this order

// SCD41 mean over the readings since the previous point.
typedef struct
{
  uint16_t co2; // ppm
  float t;      // °C, SCD41's own (self-heated)
  float rh;     // %
  uint8_t n;    // readings averaged
} co2_values_t;

// BSEC output (BME680).
typedef struct
{
  float t;    // °C, heat-compensated, t_offset applied
  float rh;   // %
  float p;    // hPa
  float gas;  // kΩ
  float iaq;  // index
  float siaq; // static IAQ
  float bvoc; // ppm, breath-VOC equivalent
  uint8_t iaq_acc;
} env_values_t;

typedef struct
{
  uint32_t seq;
  uint32_t slot_ms; // millis() of the slot this point belongs to
  bool manual;

  pm_state_t pm_state;
  pm_values_t pm; // valid only when pm_state == PM_OK
  uint8_t pm_n;

  bool co2_ok;
  co2_values_t co2;

  bool env_ok; // t, rh, p, gas (new BSEC output since the previous point)
  bool iaq_ok; // iaq, siaq, bvoc, iaq_acc
  env_values_t env;
  float dp; // dew point °C, from env t/rh
  bool rh_hi;

  float vbat; // V
} aqi_point_t;

const char *pm_state_str(pm_state_t s);
void aqi_point_print(const aqi_point_t *p); // to Serial
