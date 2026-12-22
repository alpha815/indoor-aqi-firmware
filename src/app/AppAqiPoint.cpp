#include <Arduino.h>
#include "AppAqiPoint.h"
#include "AppBatReader.h"

const char *pm_state_str(pm_state_t s)
{
  switch (s)
  {
  case PM_OK:
    return "ok";
  case PM_SKIP_SCHED:
    return "skip_sched";
  case PM_ERR:
    return "err";
  }
  return "?";
}

void aqi_point_print(const aqi_point_t *p)
{
  Serial.printf("---- point #%lu (%s) slot @ %.1f s ----\n", (unsigned long)p->seq,
                p->manual ? "manual" : "scheduled", p->slot_ms / 1000.0f);

  if (p->pm_state == PM_OK)
  {
    const pm_values_t &m = p->pm;
    Serial.printf("PM   1.0=%.1f 2.5=%.1f 4.0=%.1f 10=%.1f ug/m3 | %u readings\n", m.mc1, m.mc25, m.mc4, m.mc10,
                  p->pm_n);
    Serial.printf("NC   0.5=%.1f 1.0=%.1f 2.5=%.1f 4.0=%.1f 10=%.1f #/cm3 | size %.2f um\n", m.nc05, m.nc1, m.nc25,
                  m.nc4, m.nc10, m.tps);
  }
  else
  {
    Serial.printf("PM   %s\n", pm_state_str(p->pm_state));
  }

  if (p->co2_ok)
    Serial.printf("CO2  %u ppm (%u readings) | SCD41 T=%.2f C RH=%.1f %%\n", p->co2.co2, p->co2.n, p->co2.t,
                  p->co2.rh);
  else
    Serial.println("CO2  no reading");

  if (p->env_ok)
    Serial.printf("ENV  T=%.2f C  RH=%.1f %%  DP=%.1f C  p=%.1f hPa  gas=%.1f kOhm  rh_hi=%s\n", p->env.t,
                  p->env.rh, p->dp, p->env.p, p->env.gas, p->rh_hi ? "yes" : "no");
  else
    Serial.println("ENV  no new BSEC output");
  if (p->iaq_ok)
    Serial.printf("IAQ  %.1f (static %.1f, accuracy %u) bVOC %.2f ppm\n", p->env.iaq, p->env.siaq, p->env.iaq_acc,
                  p->env.bvoc);

  Serial.printf("BAT  %.2f V (~%u %%, resting estimate)\n", p->vbat, battery_percent(p->vbat));
}
