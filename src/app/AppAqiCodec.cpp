#include <math.h>
#include <string.h>

#include "AppAqiCodec.h"
#include "AppEnvCalc.h"
#include "LineProtocol.h"

enum
{
  AIR_BASE_LEN = 30,
  AIR_PM_LEN = 50,
  HEALTH_LEN = 37,
};

enum
{
  F_MANUAL = 0x01,
  F_RH_HI = 0x02,
  F_ENV = 0x04,
  F_IAQ = 0x08,
  F_CO2 = 0x10,
  F_PM = 0x20,
};

static const char *const PM_STATE_STR[] = {"ok", "skip_sched", "err"};
static const char *const MC_KEYS[] = {"pm1", "pm25", "pm4", "pm10"};
static const char *const NC_KEYS[] = {"nc05", "nc1", "nc25", "nc4", "nc10"};

static void put16(uint8_t *p, uint16_t v)
{
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
  put16(p, (uint16_t)v);
  put16(p + 2, (uint16_t)(v >> 16));
}

static uint16_t get16(const uint8_t *p)
{
  return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t get32(const uint8_t *p)
{
  return get16(p) | ((uint32_t)get16(p + 2) << 16);
}

// v * scale rounded and clamped into [lo, hi]; NaN -> lo.
static long scaled(float v, float scale, long lo, long hi)
{
  if (isnan(v))
    return lo;
  float s = v * scale;
  if (s <= (float)lo)
    return lo;
  if (s >= (float)hi)
    return hi;
  return lroundf(s);
}

static void put_u16s(uint8_t *p, float v, float scale)
{
  put16(p, (uint16_t)scaled(v, scale, 0, 65535));
}

static void put_i16s(uint8_t *p, float v, float scale)
{
  put16(p, (uint16_t)(int16_t)scaled(v, scale, -32767, 32767));
}

// ---------------- encode ----------------

size_t aqi_encode_air(const aqi_point_t *p, uint32_t ts, uint8_t *out, size_t cap)
{
  const bool with_pm = p->pm_state == PM_OK;
  const size_t len = with_pm ? AIR_PM_LEN : AIR_BASE_LEN;
  if (cap < len)
    return 0;
  memset(out, 0, len);

  out[0] = AQI_REC_AIR;
  put32(&out[1], ts);
  out[5] = (uint8_t)((p->manual ? F_MANUAL : 0) | (p->rh_hi ? F_RH_HI : 0) | (p->env_ok ? F_ENV : 0) |
                     (p->iaq_ok ? F_IAQ : 0) | (p->co2_ok ? F_CO2 : 0) | (with_pm ? F_PM : 0));
  out[6] = (uint8_t)(((uint8_t)p->pm_state & 0x03) | ((p->iaq_ok ? (p->env.iaq_acc & 0x03) : 0) << 4));
  out[7] = with_pm ? p->pm_n : 0;

  if (p->env_ok)
  {
    put_i16s(&out[8], p->env.t, 100.0f);
    put_u16s(&out[10], p->env.rh, 100.0f);
    put_u16s(&out[14], p->env.p, 10.0f);
    put_u16s(&out[16], p->env.gas, 10.0f);
  }
  put16(&out[12], (uint16_t)scaled(p->vbat, 1000.0f, 0, 65535));
  if (p->iaq_ok)
  {
    put_u16s(&out[18], p->env.iaq, 10.0f);
    put_u16s(&out[20], p->env.siaq, 10.0f);
    put_u16s(&out[22], p->env.bvoc, 100.0f);
  }
  if (p->co2_ok)
  {
    put16(&out[24], p->co2.co2);
    put_i16s(&out[26], p->co2.t, 100.0f);
    put_u16s(&out[28], p->co2.rh, 100.0f);
  }
  if (with_pm)
  {
    const pm_values_t &m = p->pm;
    const float mc[4] = {m.mc1, m.mc25, m.mc4, m.mc10};
    const float nc[5] = {m.nc05, m.nc1, m.nc25, m.nc4, m.nc10};
    for (int i = 0; i < 4; i++)
      put_u16s(&out[30 + 2 * i], mc[i], 10.0f);
    for (int i = 0; i < 5; i++)
      put_u16s(&out[38 + 2 * i], nc[i], 10.0f);
    put_u16s(&out[48], m.tps, 1000.0f);
  }
  return len;
}

size_t aqi_encode_health(const aqi_health_t *h, uint8_t *out, size_t cap)
{
  if (cap < HEALTH_LEN)
    return 0;
  out[0] = AQI_REC_HEALTH;
  put32(&out[1], h->ts);
  out[5] = (uint8_t)h->rssi;
  put32(&out[6], h->heap);
  put32(&out[10], h->heap_min);
  put32(&out[14], h->uptime_s);
  put32(&out[18], h->cache_records);
  put32(&out[22], h->boot);
  put32(&out[26], h->sps_st);
  put16(&out[30], h->sens_rst);
  put32(&out[32], h->co2_cal);
  out[36] = h->co2_asc ? 0x01 : 0;
  return HEALTH_LEN;
}

// ---------------- decode to line protocol ----------------

static void tags(LineProtocol &lp, const char *meas, const aqi_tags_t *t)
{
  lp.measurement(meas).tag("dev", t->dev).tag("loc", t->loc).tag("hw", t->hw);
}

static size_t air_to_line(const uint8_t *rec, size_t len, const aqi_tags_t *t, char *out, size_t cap)
{
  if (len != AIR_BASE_LEN && len != AIR_PM_LEN)
    return 0;
  const uint8_t flags = rec[5];
  const uint8_t pm_state = rec[6] & 0x03;
  const bool with_pm = flags & F_PM;
  if (pm_state > PM_ERR || with_pm != (len == AIR_PM_LEN) || with_pm != (pm_state == PM_OK))
    return 0;

  LineProtocol lp(out, cap);
  tags(lp, "air", t);

  if (with_pm)
  {
    for (int i = 0; i < 4; i++)
      lp.fieldInt(MC_KEYS[i], (get16(&rec[30 + 2 * i]) + 5) / 10); // whole µg/m³ (shared integer keys)
    for (int i = 0; i < 5; i++)
      lp.field(NC_KEYS[i], get16(&rec[38 + 2 * i]) / 10.0f, 1);
    lp.field("tps", get16(&rec[48]) / 1000.0f, 2);
    lp.fieldInt("pm_n", rec[7]);
  }
  if (flags & F_CO2)
  {
    lp.fieldInt("co2", get16(&rec[24]));
    lp.field("t_co2", (int16_t)get16(&rec[26]) / 100.0f, 2);
    lp.field("rh_co2", get16(&rec[28]) / 100.0f, 2);
  }
  if (flags & F_ENV)
  {
    const float tc = (int16_t)get16(&rec[8]) / 100.0f;
    const float rh = get16(&rec[10]) / 100.0f;
    lp.field("t", tc, 2).field("rh", rh, 2).field("dp", dew_point(tc, rh), 2);
    lp.field("p", get16(&rec[14]) / 10.0f, 1);
    lp.field("gas", get16(&rec[16]) / 10.0f, 1);
  }
  if (flags & F_IAQ)
  {
    lp.field("iaq", get16(&rec[18]) / 10.0f, 1);
    lp.field("siaq", get16(&rec[20]) / 10.0f, 1);
    lp.field("bvoc", get16(&rec[22]) / 100.0f, 2);
    lp.fieldInt("iaq_acc", (rec[6] >> 4) & 0x03);
  }
  const uint16_t mv = get16(&rec[12]);
  if (mv)
    lp.field("vbat", mv / 1000.0f, 3);
  lp.fieldStr("pm_state", PM_STATE_STR[pm_state]);
  lp.fieldBool("rh_hi", flags & F_RH_HI);
  lp.fieldBool("man", flags & F_MANUAL);
  lp.timestamp(get32(&rec[1]));
  return lp.end();
}

static size_t health_to_line(const uint8_t *rec, size_t len, const aqi_tags_t *t, char *out, size_t cap)
{
  if (len != HEALTH_LEN)
    return 0;
  LineProtocol lp(out, cap);
  tags(lp, "health", t);
  lp.fieldInt("rssi", (int8_t)rec[5]);
  lp.fieldInt("heap", get32(&rec[6]));
  lp.fieldInt("heap_min", get32(&rec[10]));
  lp.fieldInt("up", get32(&rec[14]));
  lp.fieldInt("cache", get32(&rec[18]));
  lp.fieldInt("boot", get32(&rec[22]));
  lp.fieldStr("fw", t->fw);
  const uint32_t sps_st = get32(&rec[26]);
  if (sps_st != AQI_SPS_ST_NONE)
    lp.fieldInt("sps_st", sps_st);
  lp.fieldInt("sens_rst", get16(&rec[30]));
  const uint32_t cal = get32(&rec[32]);
  if (cal)
    lp.fieldInt("co2_cal", cal);
  lp.fieldBool("co2_asc", rec[36] & 0x01);
  lp.timestamp(get32(&rec[1]));
  return lp.end();
}

size_t aqi_record_to_line(const uint8_t *rec, size_t len, const aqi_tags_t *tags, char *out, size_t cap)
{
  if (len < 5)
    return 0;
  switch (rec[0])
  {
  case AQI_REC_AIR:
    return air_to_line(rec, len, tags, out, cap);
  case AQI_REC_HEALTH:
    return health_to_line(rec, len, tags, out, cap);
  default:
    return 0; // outdoor (1, 2) or unknown layouts
  }
}
