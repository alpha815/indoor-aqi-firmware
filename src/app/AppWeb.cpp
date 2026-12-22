#include <Arduino.h>
#include <esp_timer.h>

#include "App.h"
#include "AppAqiCodec.h"
#include "AppBatReader.h"
#include "AppConfig.h"
#include "AppEnvCalc.h"
#include "AppLog.h"
#include "AppMeasCycle.h"
#include "AppNet.h"
#include "AppSensors.h"
#include "AppUplink.h"
#include "AppWeb.h"
#include "AppWebPage.h"
#include "JsonWriter.h"
#include "WebPortal.h"

static WebPortal s_web;
static char s_json[APP_WEB_JSON_CAP]; // only used with the app lock held
static aqi_point_t s_new_point;       // loop task only
static bool s_new_point_ready;
static uint32_t s_status_ms;

// ---------------- JSON ----------------

static void write_point(JsonWriter *j, const char *key, const aqi_point_t *p)
{
  j->beginObject(key);
  j->integer("seq", p->seq);
  if (net_time_valid())
    j->integer("ts", net_ms_to_epoch(p->slot_ms));
  else
    j->null("ts");
  j->integer("age_s", (int32_t)(millis() - p->slot_ms) / 1000);
  j->boolean("manual", p->manual);
  j->str("pm_state", pm_state_str(p->pm_state));

  if (p->pm_state == PM_OK)
  {
    const pm_values_t &m = p->pm;
    j->beginObject("pm")
        .num("pm1", m.mc1, 1)
        .num("pm25", m.mc25, 1)
        .num("pm4", m.mc4, 1)
        .num("pm10", m.mc10, 1)
        .num("nc05", m.nc05, 1)
        .num("nc1", m.nc1, 1)
        .num("nc25", m.nc25, 1)
        .num("nc4", m.nc4, 1)
        .num("nc10", m.nc10, 1)
        .num("tps", m.tps, 2)
        .integer("n", p->pm_n)
        .endObject();
  }
  else
  {
    j->null("pm");
  }

  if (p->co2_ok)
    j->integer("co2", p->co2.co2).num("t_co2", p->co2.t, 2).num("rh_co2", p->co2.rh, 1).integer("co2_n", p->co2.n);
  else
    j->null("co2").null("t_co2").null("rh_co2");

  if (p->env_ok)
    j->num("t", p->env.t, 2)
        .num("rh", p->env.rh, 1)
        .num("dp", p->dp, 1)
        .num("p", p->env.p, 1)
        .num("gas", p->env.gas, 1);
  else
    j->null("t").null("rh").null("dp").null("p").null("gas");
  if (p->iaq_ok)
    j->num("iaq", p->env.iaq, 1)
        .num("siaq", p->env.siaq, 1)
        .num("bvoc", p->env.bvoc, 2)
        .integer("iaq_acc", p->env.iaq_acc);
  else
    j->null("iaq").null("siaq").null("bvoc").null("iaq_acc");
  j->boolean("rh_hi", p->rh_hi);
  j->num("vbat", p->vbat, 3);
  j->endObject();
}

// SCD41 state, also the body of GET /api/co2 (calibration page).
static void write_scd(JsonWriter *j, const sens_status_t *s)
{
  char buf[24];
  j->beginObject("scd").boolean("present", s->scd_present);
  if (s->scd_present)
  {
    snprintf(buf, sizeof(buf), "%012llX", (unsigned long long)s->scd_serial);
    j->str("serial", buf)
        .boolean("running", s->scd_running)
        .str("mode", s->scd_mode ? "low-power" : "periodic")
        .boolean("asc", s->scd_asc)
        .integer("run_s", s->scd_run_ms / 1000);
    if (s->scd_have)
      j->integer("co2", s->scd_co2).num("t", s->scd_t, 2).num("rh", s->scd_rh, 1).integer("age_s", s->scd_age_ms / 1000);
    else
      j->null("co2");
    j->boolean("stable", s->scd_stable);
    if (s->scd_spread < 0)
      j->null("spread");
    else
      j->integer("spread", s->scd_spread);
    if (isnan(s->scd_pressure))
      j->null("pressure");
    else
      j->num("pressure", s->scd_pressure, 1);
    j->boolean("cal_ready", co2_calibration_check() == SENS_OK)
        .integer("cal_min_run_s", APP_CO2_FRC_MIN_RUN_S)
        .integer("stable_window_s", APP_CO2_STABLE_WINDOW_S)
        .integer("stable_min_n", APP_CO2_STABLE_MIN_N)
        .integer("stable_ppm", APP_CO2_STABLE_PPM);
    if (s->cal_session_s < 0)
      j->null("session_s");
    else
      j->integer("session_s", s->cal_session_s);
    j->integer("session_dropped", s->cal_dropped);
    j->beginObject("frc").str("result", s->frc_result);
    if (s->frc_ts)
      j->integer("ts", s->frc_ts).integer("corr", s->frc_corr).integer("ref", s->frc_ref);
    else
      j->null("ts");
    j->endObject();
  }
  j->integer("restarts", s->scd_restarts).integer("errors", s->scd_errors).endObject();

}

static void write_sensors(JsonWriter *j, const sens_status_t *s)
{
  char buf[24];
  j->beginObject("sens");
  j->beginObject("power")
      .boolean("on", s->power_on)
      .boolean("settling", s->power_settling)
      .integer("cycles", s->power_cycles)
      .str("reason", s->power_reason);
  if (s->power_age_s < 0)
    j->null("age_s");
  else
    j->integer("age_s", s->power_age_s);
  j->endObject();

  j->beginObject("sps").boolean("present", s->sps_present);
  if (s->sps_present)
  {
    snprintf(buf, sizeof(buf), "%u.%u", s->sps_fw_major, s->sps_fw_minor);
    j->str("serial", s->sps_serial)
        .str("fw", buf)
        .boolean("on", s->sps_on)
        .boolean("cleaning", s->sps_cleaning)
        .num("on_s", s->sps_on_ms / 1000.0, 1)
        .integer("readings", s->sps_readings)
        .boolean("clean_pending", s->sps_clean_pending);
    if (s->sps_status == AQI_SPS_ST_NONE)
      j->null("status");
    else
      j->integer("status", s->sps_status);
    if (s->sps_last_clean)
      j->integer("last_clean", s->sps_last_clean);
    else
      j->null("last_clean");
  }
  j->integer("errors", s->sps_errors).endObject();

  write_scd(j, s);

  j->beginObject("bme").boolean("present", s->bme_present);
  if (s->bme_present)
  {
    snprintf(buf, sizeof(buf), "0x%02X", s->bme_addr);
    j->str("addr", buf).str("bsec", s->bsec_version).str("mode", s->bsec_mode ? "ULP" : "LP");
    j->num("t_offset", config_app()->t_offset, 2);
    if (s->bsec_have)
      j->integer("age_s", s->bsec_age_ms / 1000)
          .integer("iaq_acc", s->env.iaq_acc)
          .num("t", s->env.t, 2)
          .num("rh", s->env.rh, 1);
    else
      j->null("age_s");
    j->num("stab", s->bsec_stab, 0).num("run_in", s->bsec_runin, 0).boolean("restored", s->bsec_state_restored);
    if (s->bsec_saved_age_s < 0)
      j->null("saved_age_s");
    else
      j->integer("saved_age_s", s->bsec_saved_age_s);
    j->integer("warnings", s->bsec_warnings).integer("status", s->bsec_last_status);
  }
  j->integer("errors", s->bme_errors).endObject();
  j->endObject();
}

static bool build_status(JsonWriter *j)
{
  net_status_t n;
  cycle_status_t c;
  sens_status_t s;
  upl_status_t u;
  aqi_point_t p;
  net_status(&n);
  cycle_status(&c);
  sensors_status(&s);
  uplink_status(&u);
  float v = battery_read_v();

  j->beginObject();
  j->beginObject("dev")
      .str("id", config_device_id())
      .str("loc", config_net()->loc)
      .str("host", net_hostname())
      .str("fw", APP_FW_VERSION)
      .integer("boot", config_boot_count())
      .integer("uptime_s", esp_timer_get_time() / 1000000)
      .integer("heap", ESP.getFreeHeap())
      .integer("heap_min", ESP.getMinFreeHeap())
      .str("update", app_update_state())
      .boolean("cfg_pending", config_pending())
      .endObject();

  j->beginObject("net")
      .boolean("up", n.up)
      .str("ssid", n.ssid)
      .str("ip", n.ip)
      .integer("rssi", n.rssi)
      .integer("connects", n.connects)
      .integer("down_s", n.down_ms / 1000)
      .boolean("ap", n.ap)
      .boolean("ap_forced", n.ap_forced)
      .str("ap_ip", n.ap_ip)
      .endObject();

  j->beginObject("time")
      .boolean("valid", n.time_valid)
      .integer("epoch", n.epoch)
      .integer("syncs", n.syncs)
      .str("source", n.time_source)
      .integer("last_sync", n.last_sync)
      .integer("drift_max_s", APP_CLOCK_DRIFT_MAX_S)
      .integer("ntp_every_s", APP_NTP_SYNC_S)
      .endObject();

  j->beginObject("bat").num("v", v, 2);
  if (isnan(v))
    j->null("pct");
  else
    j->integer("pct", battery_percent(v));
  j->endObject();

  const app_cfg_t *cfg = config_app();
  j->beginObject("cycle")
      .str("phase", c.phase)
      .num("phase_s", c.phase_ms / 1000.0, 1)
      .num("next_s", c.next_point_ms / 1000.0, 1)
      .boolean("next_pm", c.next_pm)
      .boolean("next_clean", c.next_clean)
      .boolean("active", cycle_active())
      .boolean("in_cycle", c.in_cycle);
  if (c.in_cycle)
    j->boolean("manual", c.manual).num("point_s", c.point_ms / 1000.0, 1).str("pm", c.pm).integer("frames", c.frames);
  j->integer("interval_s", cfg->interval_s)
      .integer("pm_period_m", cfg->pm_period_m)
      .integer("warmup_s", cfg->warmup_s)
      .integer("sample_max_s", cfg->sample_max_s)
      .integer("frames_target", cfg->frames)
      .integer("cycles", c.cycles)
      .integer("pm_err", c.pm_err_cycles)
      .endObject();

  write_sensors(j, &s);

  if (cycle_last_point(&p))
    write_point(j, "point", &p);
  else
    j->null("point");

  j->beginObject("uplink")
      .integer("live", u.sent_live)
      .integer("from_cache", u.sent_cached)
      .integer("to_cache", u.to_cache)
      .integer("dropped", u.dropped)
      .integer("errors", u.write_errors)
      .str("last", u.last_result)
      .integer("status", u.last_status)
      .str("msg", u.last_message);
  if (u.last_ok_age_ms < 0)
    j->null("ok_age_s");
  else
    j->integer("ok_age_s", u.last_ok_age_ms / 1000);
  j->integer("ms", u.last_duration_ms).integer("retry_s", (u.retry_in_ms + 999) / 1000).integer("held", u.held);
  j->endObject();

  j->beginObject("cache")
      .boolean("ok", u.cache_ok)
      .integer("records", u.cache_records)
      .integer("bytes", u.cache_bytes)
      .integer("capacity", u.cache_capacity)
      .integer("dropped_full", u.cache_dropped_full)
      .integer("dropped_corrupt", u.cache_dropped_corrupt)
      .endObject();

  j->endObject();
  return j->ok();
}

static bool build_config(JsonWriter *j)
{
  char value[160];
  cfg_key_info_t k;

  j->beginObject()
      .boolean("pending", config_pending())
      .integer("pm_min_sleep_s", APP_PM_MIN_SLEEP_S)
      .beginArray("keys");
  for (size_t i = 0; i < config_key_count(); i++)
  {
    if (!config_key(i, &k, value, sizeof(value)))
      continue;
    j->beginObject().str("key", k.name);
    switch (k.type)
    {
    case CFG_TYPE_STR:
      j->str("type", "str").integer("max", k.max_len);
      if (k.secret)
        j->boolean("secret", true).boolean("set", k.set);
      else
        j->str("value", value);
      break;
    case CFG_TYPE_INT:
      j->str("type", "int").raw("value", value).num("min", k.min, 0).num("max", k.max, 0);
      break;
    case CFG_TYPE_FLOAT:
      j->str("type", "float").raw("value", value).num("min", k.min, 1).num("max", k.max, 1);
      break;
    }
    j->boolean("live", k.live).endObject();
  }
  j->endArray().endObject();
  return j->ok();
}

static const char *const SCAN_STATE[] = {"idle", "running", "done", "failed"};
static const char *const JOIN_STATE[] = {"idle", "trying", "ok", "failed"};

static bool build_wifi(JsonWriter *j)
{
  net_status_t n;
  net_status(&n);
  net_join_t jn;
  net_join_status(&jn);
  uint32_t scan_age = 0;
  const net_scan_state_t scan = net_scan_state(&scan_age);

  j->beginObject();
  j->str("host", net_hostname());
  j->beginObject("sta")
      .str("ssid", n.ssid)
      .boolean("up", n.up)
      .str("ip", n.ip)
      .integer("rssi", n.rssi)
      .integer("ch", n.channel)
      .integer("down_s", n.down_ms / 1000)
      .endObject();
  j->beginObject("ap")
      .boolean("on", n.ap)
      .boolean("forced", n.ap_forced)
      .str("ssid", net_ap_ssid())
      .str("ip", n.ap_ip)
      .integer("clients", n.ap_clients)
      .integer("close_in_s", (n.ap_close_ms + 999) / 1000)
      .integer("fallback_s", config_net()->ap_fallback_s)
      .integer("retry_s", n.ap_clients ? APP_WIFI_RETRY_AP_CLIENTS_S : APP_WIFI_RETRY_S)
      .integer("close_delay_s", APP_AP_CLOSE_DELAY_S)
      .endObject();
  j->beginObject("join")
      .str("state", JOIN_STATE[jn.state])
      .str("ssid", jn.ssid)
      .str("error", jn.error)
      .integer("reason", jn.reason)
      .integer("elapsed_s", jn.elapsed_ms / 1000)
      .integer("timeout_s", APP_WIFI_JOIN_TIMEOUT_S)
      .endObject();
  j->beginObject("scan").str("state", SCAN_STATE[scan]).integer("age_s", scan_age / 1000).beginArray("nets");
  for (size_t i = 0; i < net_scan_count(); i++)
  {
    const net_ap_t *a = net_scan_get(i);
    j->beginObject()
        .str("ssid", a->ssid)
        .integer("rssi", a->rssi)
        .integer("ch", a->channel)
        .str("auth", net_auth_name(a->auth))
        .boolean("ok", net_auth_supported(a->auth))
        .endObject();
  }
  j->endArray().endObject().endObject();
  return j->ok();
}

// ---------------- routes (AsyncTCP task) ----------------

static bool lock_or_busy(AsyncWebServerRequest *r)
{
  if (app_lock(APP_WEB_LOCK_MS))
    return true;
  WebPortal::sendError(r, 503, "busy, try again");
  return false;
}

static void send_built(AsyncWebServerRequest *r, bool ok)
{
  if (ok)
    WebPortal::sendJson(r, 200, s_json);
  else
    WebPortal::sendError(r, 500, "response too large");
}

static void route_status(AsyncWebServerRequest *r)
{
  if (!lock_or_busy(r))
    return;
  JsonWriter j(s_json, sizeof(s_json));
  send_built(r, build_status(&j));
  app_unlock();
}

// Calibration page: SCD41 state plus the recent readings ([age_s, ppm], oldest first).
static bool build_co2(JsonWriter *j)
{
  sens_status_t s;
  sensors_status(&s);
  uint32_t age[CO2_HIST_MAX];
  uint16_t ppm[CO2_HIST_MAX];
  const uint8_t n = co2_history(age, ppm, CO2_HIST_MAX);
  j->beginObject();
  write_scd(j, &s);
  j->integer("ref_ppm", config_app()->co2_ref_ppm).beginArray("hist");
  for (uint8_t i = 0; i < n; i++)
    j->beginArray().integer(nullptr, age[i] / 1000).integer(nullptr, ppm[i]).endArray();
  j->endArray().endObject();
  return j->ok();
}

static void route_co2_get(AsyncWebServerRequest *r)
{
  if (!lock_or_busy(r))
    return;
  JsonWriter j(s_json, sizeof(s_json));
  send_built(r, build_co2(&j));
  app_unlock();
}

// start=1: begin a calibration session; start=0: end it.
static void route_co2_session(AsyncWebServerRequest *r)
{
  const AsyncWebParameter *p = r->getParam("start", true);
  if (!p || (p->value() != "0" && p->value() != "1"))
  {
    WebPortal::sendError(r, 400, "start must be 0 or 1");
    return;
  }
  if (!lock_or_busy(r))
    return;
  if (co2_cal_session(p->value() == "1") == SENS_OK)
    WebPortal::sendOk(r);
  else
    WebPortal::sendError(r, 409, "CO2 sensor not detected");
  app_unlock();
}

static void route_config_get(AsyncWebServerRequest *r)
{
  if (!lock_or_busy(r))
    return;
  JsonWriter j(s_json, sizeof(s_json));
  send_built(r, build_config(&j));
  app_unlock();
}

// All given keys are checked, then saved and (measurement settings) applied, or none of them.
static void route_config_post(AsyncWebServerRequest *r)
{
  if (!lock_or_busy(r))
    return;

  JsonWriter j(s_json, sizeof(s_json));
  uint16_t applied = 0;
  bool failed = false;
  char msg[96];
  cfg_key_info_t k;

  config_snapshot();
  j.beginObject().beginObject("errors");
  for (size_t i = 0; i < r->params(); i++)
  {
    const AsyncWebParameter *p = r->getParam(i);
    if (!p || !p->isPost() || p->isFile())
      continue;
    const char *key = p->name().c_str();
    switch (config_set(key, p->value().c_str()))
    {
    case CFG_OK:
      applied++;
      break;
    case CFG_ERR_RANGE:
      failed = true;
      config_key(config_key_index(key), &k, msg, sizeof(msg));
      snprintf(msg, sizeof(msg), "must be %g to %g", k.min, k.max);
      j.str(key, msg);
      break;
    case CFG_ERR_KEY:
      failed = true;
      j.str(key, "unknown key");
      break;
    default:
      failed = true;
      j.str(key, "invalid value");
      break;
    }
  }
  // Rules between settings, once every value is in.
  const char *bad_key;
  if (!failed && applied && config_check(&bad_key, msg, sizeof(msg)) != CFG_OK)
  {
    failed = true;
    j.str(bad_key, msg);
  }
  j.endObject();

  int code = 200;
  bool saved = false;
  if (failed)
  {
    config_restore();
    code = 400;
  }
  else if (applied == 0)
  {
    code = 400;
  }
  else
  {
    saved = config_save() == CFG_OK;
    code = saved ? 200 : 500;
  }

  if (saved)
    LOGI("web", "%u setting(s) saved%s", applied,
         config_pending() ? "; network settings apply after reboot" : ", applied");
  else if (failed)
    LOGW("web", "settings rejected, nothing changed");

  j.boolean("ok", saved).integer("applied", failed ? 0 : applied).boolean("saved", saved);
  j.boolean("pending", config_pending()).boolean("restart", config_pending());
  if (applied == 0 && !failed)
    j.str("error", "no settings in request (form-encoded key=value expected)");
  j.endObject();

  if (j.ok())
    WebPortal::sendJson(r, code, s_json);
  else
    WebPortal::sendError(r, 500, "response too large");
  app_unlock();
}

static void route_config_defaults(AsyncWebServerRequest *r)
{
  if (!lock_or_busy(r))
    return;
  config_load_defaults();
  bool saved = config_save() == CFG_OK;
  LOGI("web", "settings reset to defaults%s",
       !saved ? ", save FAILED" : config_pending() ? "; network settings apply after reboot" : ", applied");
  if (saved)
    WebPortal::sendOk(r);
  else
    WebPortal::sendError(r, 500, "save failed");
  app_unlock();
}

static void route_measure(AsyncWebServerRequest *r)
{
  if (!lock_or_busy(r))
    return;
  LOGI("web", "manual measurement requested");
  app_request_measure();
  WebPortal::sendOk(r);
  app_unlock();
}

// ppm (optional): reference value, default co2_ref_ppm. Runs in the loop task (about 1 s).
static void route_co2_calibrate(AsyncWebServerRequest *r)
{
  const AsyncWebParameter *ppm = r->getParam("ppm", true);
  long ref = 0;
  if (ppm)
  {
    char *end = nullptr;
    ref = strtol(ppm->value().c_str(), &end, 10);
    if (end == ppm->value().c_str() || *end || ref < APP_MIN_CO2_REF_PPM || ref > APP_MAX_CO2_REF_PPM)
    {
      WebPortal::sendError(r, 400, "ppm must be 400 to 2000");
      return;
    }
  }
  if (!lock_or_busy(r))
    return;
  if (!ppm)
    ref = config_app()->co2_ref_ppm;
  switch (co2_request_calibration((uint16_t)ref))
  {
  case SENS_OK:
    LOGI("web", "CO2 calibration to %ld ppm requested", ref);
    WebPortal::sendOk(r);
    break;
  case SENS_ERR_NOT_READY:
    WebPortal::sendError(r, 409, "the CO2 sensor must measure for 3 minutes first");
    break;
  default:
    WebPortal::sendError(r, 409, "CO2 sensor not detected");
    break;
  }
  app_unlock();
}

static void route_sps_clean(AsyncWebServerRequest *r)
{
  if (!lock_or_busy(r))
    return;
  if (pm_present())
  {
    LOGI("web", "SPS30 fan cleaning requested");
    pm_request_clean();
    WebPortal::sendOk(r);
  }
  else
  {
    WebPortal::sendError(r, 409, "PM sensor not detected");
  }
  app_unlock();
}

static void route_bsec_reset(AsyncWebServerRequest *r)
{
  if (!lock_or_busy(r))
    return;
  LOGW("web", "BSEC state reset requested");
  bsec_request_reset();
  WebPortal::sendOk(r);
  app_unlock();
}

static void route_power_cycle(AsyncWebServerRequest *r)
{
  if (!lock_or_busy(r))
    return;
  LOGW("web", "sensor power cycle requested");
  sensors_request_power_cycle();
  WebPortal::sendOk(r);
  app_unlock();
}

static void route_cache_flush(AsyncWebServerRequest *r)
{
  if (!lock_or_busy(r))
    return;
  LOGI("web", "cache flush requested");
  uplink_flush();
  WebPortal::sendOk(r);
  app_unlock();
}

static void route_cache_clear(AsyncWebServerRequest *r)
{
  if (!lock_or_busy(r))
    return;
  LOGW("web", "cache clear requested");
  uplink_cache_clear();
  WebPortal::sendOk(r);
  app_unlock();
}

static void route_wifi_get(AsyncWebServerRequest *r)
{
  if (!lock_or_busy(r))
    return;
  JsonWriter j(s_json, sizeof(s_json));
  send_built(r, build_wifi(&j));
  app_unlock();
}

static void route_wifi_scan(AsyncWebServerRequest *r)
{
  if (!lock_or_busy(r))
    return;
  if (net_scan_request() == NET_OK)
    WebPortal::sendOk(r);
  else
    WebPortal::sendError(r, 409, "a scan or connection attempt is already running");
  app_unlock();
}

static void route_wifi_join(AsyncWebServerRequest *r)
{
  const AsyncWebParameter *ssid = r->getParam("ssid", true);
  const AsyncWebParameter *pass = r->getParam("pass", true);
  if (!ssid)
  {
    WebPortal::sendError(r, 400, "ssid missing");
    return;
  }
  if (!lock_or_busy(r))
    return;
  switch (net_join_request(ssid->value().c_str(), pass ? pass->value().c_str() : ""))
  {
  case NET_OK:
    LOGI("web", "join \"%s\" requested", ssid->value().c_str());
    WebPortal::sendOk(r);
    break;
  case NET_ERR_BUSY:
    WebPortal::sendError(r, 409, "a scan or connection attempt is already running");
    break;
  default:
    WebPortal::sendError(r, 400, "network name must be 1 to 32 characters, password empty or 8 to 64");
    break;
  }
  app_unlock();
}

static void route_wifi_ap(AsyncWebServerRequest *r)
{
  const AsyncWebParameter *on = r->getParam("on", true);
  if (!on || (on->value() != "0" && on->value() != "1"))
  {
    WebPortal::sendError(r, 400, "on must be 0 or 1");
    return;
  }
  if (!lock_or_busy(r))
    return;
  net_ap_request(on->value() == "1");
  WebPortal::sendOk(r);
  app_unlock();
}

static void route_time(AsyncWebServerRequest *r)
{
  const AsyncWebParameter *ms = r->getParam("ms", true);
  char *end = nullptr;
  const uint64_t v = ms ? strtoull(ms->value().c_str(), &end, 10) : 0;
  if (!ms || end == ms->value().c_str() || *end)
  {
    WebPortal::sendError(r, 400, "ms (epoch milliseconds) missing or invalid");
    return;
  }
  if (!lock_or_busy(r))
    return;
  const AsyncWebParameter *mode = r->getParam("auto", true);
  const bool force = !(mode && mode->value() == "1");
  int32_t off = 0;
  bool applied = false;
  if (net_time_set(v, force, &off, &applied) == NET_OK)
  {
    char body[64];
    snprintf(body, sizeof(body), "{\"ok\":true,\"applied\":%s,\"offset_ms\":%ld}", applied ? "true" : "false",
             (long)off);
    WebPortal::sendJson(r, 200, body);
  }
  else
  {
    WebPortal::sendError(r, 400, "time out of range");
  }
  app_unlock();
}

static void route_factory_reset(AsyncWebServerRequest *r)
{
  if (!lock_or_busy(r))
    return;
  LOGW("web", "factory reset requested");
  app_request_factory_reset();
  WebPortal::sendOk(r);
  app_unlock();
}

// ---------------- public ----------------

web_err_t web_init(void)
{
  WebPortal::Config wc = {
      .port = APP_WEB_PORT,
      .fwVersion = APP_FW_VERSION,
      .hostname = net_hostname(),
      .logs = log_ring(),
      .logBurst = APP_WEB_LOG_BURST,
      .rebootDelayMs = APP_REBOOT_DELAY_MS,
  };
  if (!s_web.begin(wc))
  {
    LOGE("web", "server start failed");
    return WEB_ERR_START;
  }

  static const WebPortal::Asset assets[] = {
      {"/index.html", "text/html", web_page_gz, web_page_gz_len, true},
  };
  s_web.setAssets(assets, sizeof(assets) / sizeof(assets[0]));

  AsyncWebServer &srv = s_web.server();
  // More specific paths first: "/api/config" also matches "/api/config/...".
  srv.on("/api/status", HTTP_GET, route_status);
  srv.on("/api/config/defaults", HTTP_POST, route_config_defaults);
  srv.on("/api/config", HTTP_GET, route_config_get);
  srv.on("/api/config", HTTP_POST, route_config_post);
  srv.on("/api/measure", HTTP_POST, route_measure);
  srv.on("/api/co2/calibrate", HTTP_POST, route_co2_calibrate);
  srv.on("/api/co2/session", HTTP_POST, route_co2_session);
  srv.on("/api/co2", HTTP_GET, route_co2_get);
  srv.on("/api/sps/clean", HTTP_POST, route_sps_clean);
  srv.on("/api/bsec/reset", HTTP_POST, route_bsec_reset);
  srv.on("/api/sensors/power-cycle", HTTP_POST, route_power_cycle);
  srv.on("/api/cache/flush", HTTP_POST, route_cache_flush);
  srv.on("/api/cache/clear", HTTP_POST, route_cache_clear);
  srv.on("/api/wifi/scan", HTTP_POST, route_wifi_scan);
  srv.on("/api/wifi/join", HTTP_POST, route_wifi_join);
  srv.on("/api/wifi/ap", HTTP_POST, route_wifi_ap);
  srv.on("/api/wifi", HTTP_GET, route_wifi_get);
  srv.on("/api/factory-reset", HTTP_POST, route_factory_reset);
  srv.on("/api/time", HTTP_POST, route_time);

  LOGI("web", "listening on port %u, http://%s.local/", APP_WEB_PORT, net_hostname());
  return WEB_OK;
}

void web_point(const aqi_point_t *p)
{
  s_new_point = *p;
  s_new_point_ready = true;
}

void web_run(void)
{
  s_web.run();

  if (s_web.eventClients() == 0)
  {
    s_new_point_ready = false;
    return;
  }

  uint32_t now = millis();
  bool status_due = now - s_status_ms >= APP_WEB_STATUS_MS;
  if (!status_due && !s_new_point_ready)
    return;
  if (!app_lock(APP_WEB_LOCK_MS))
    return;

  if (s_new_point_ready)
  {
    JsonWriter j(s_json, sizeof(s_json));
    write_point(&j, nullptr, &s_new_point);
    if (j.ok())
      s_web.event("point", s_json);
    s_new_point_ready = false;
  }
  if (status_due)
  {
    s_status_ms = now;
    JsonWriter j(s_json, sizeof(s_json));
    if (build_status(&j))
      s_web.event("status", s_json);
  }
  app_unlock();
}
