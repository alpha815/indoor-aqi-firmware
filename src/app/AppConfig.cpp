#include <Arduino.h>
#include <math.h>
#include <stddef.h>
#include <Preferences.h>
#include <esp_mac.h>

#include "AppConfig.h"
#include "AppLog.h"

const app_cfg_t APP_CFG_DEFAULT = {
    .interval_s = APP_DEF_INTERVAL_S,
    .pm_period_m = APP_DEF_PM_PERIOD_M,
    .warmup_s = APP_DEF_WARMUP_S,
    .frames = APP_DEF_FRAMES,
    .sample_max_s = APP_DEF_SAMPLE_MAX_S,
    .rh_flag = APP_DEF_RH_FLAG,
    .sps_clean_d = APP_DEF_SPS_CLEAN_D,
    .bsec_mode = APP_DEF_BSEC_MODE,
    .t_offset = APP_DEF_T_OFFSET,
    .co2_mode = APP_DEF_CO2_MODE,
    .co2_asc = APP_DEF_CO2_ASC,
    .co2_ref_ppm = APP_DEF_CO2_REF_PPM,
    .co2_alt_m = APP_DEF_CO2_ALT_M,
};

const net_cfg_t NET_CFG_DEFAULT = {
    .wifi_ssid = SECRET_WIFI_SSID,
    .wifi_pass = SECRET_WIFI_PASS,
    .ifx_url = SECRET_INFLUX_URL,
    .ifx_org = SECRET_INFLUX_ORG,
    .ifx_bucket = SECRET_INFLUX_BUCKET,
    .ifx_token = SECRET_INFLUX_TOKEN,
    .ntp_server = APP_DEF_NTP_SERVER,
    .loc = APP_DEF_LOC,
    .ap_pass = APP_DEF_AP_PASS,
    .ap_fallback_s = APP_DEF_AP_FALLBACK_S,
};

typedef enum
{
  K_STR,
  K_U32,
  K_U8,
  K_F32,
} key_type_t;

typedef struct
{
  const char *name;
  key_type_t type;
  void *ptr;
  uint16_t size;
  bool secret;
  bool live;       // takes effect when saved (else after a restart)
  double min, max; // numbers: accepted range
} cfg_key_t;

// Active settings. The network part is loaded at boot and stays (other tasks read it; Wi-Fi
// credentials and the hotspot settings excepted, see config_store_wifi and config_save). The measurement part (app_cfg_t) is replaced
// by config_save(); only the app loop and web handlers holding the app lock read it.
static app_cfg_t s_app;
static net_cfg_t s_net;
static uint32_t s_app_gen; // bumped whenever s_app changes
static uint32_t s_net_gen; // bumped whenever a live network setting (hotspot) changes
// Edited settings: what set/save/defaults work on.
static app_cfg_t s_app_edit;
static net_cfg_t s_net_edit;
// config_snapshot() copy of the edited settings
static app_cfg_t s_app_snap;
static net_cfg_t s_net_snap;
static char s_dev_id[13];
static uint32_t s_boots;
static uint8_t s_boot_bsec_mode; // BSEC mode the sensors were started with (changes need a restart)

#define NET_KEY(n, f, secret) {n, K_STR, s_net_edit.f, sizeof(s_net_edit.f), secret, false, 0, 0}
// Hotspot settings: network ones that apply when saved (config_net_generation()).
#define NET_KEY_LIVE(n, f, secret) {n, K_STR, s_net_edit.f, sizeof(s_net_edit.f), secret, true, 0, 0}
#define NET_NUM_LIVE(n, t, f, lo, hi) {n, t, &s_net_edit.f, sizeof(s_net_edit.f), false, true, (double)(lo), (double)(hi)}
#define APP_KEY(n, t, f, lo, hi) {n, t, &s_app_edit.f, sizeof(s_app_edit.f), false, true, (double)(lo), (double)(hi)}
#define APP_KEY_RESTART(n, t, f, lo, hi) {n, t, &s_app_edit.f, sizeof(s_app_edit.f), false, false, (double)(lo), (double)(hi)}

static const cfg_key_t KEYS[] = {
    NET_KEY("wifi_ssid", wifi_ssid, false),
    NET_KEY("wifi_pass", wifi_pass, true),
    NET_KEY("ifx_url", ifx_url, false),
    NET_KEY("ifx_org", ifx_org, false),
    NET_KEY("ifx_bucket", ifx_bucket, false),
    NET_KEY("ifx_token", ifx_token, true),
    NET_KEY("ntp_server", ntp_server, false),
    NET_KEY("loc", loc, false),
    NET_KEY_LIVE("ap_pass", ap_pass, true),
    NET_NUM_LIVE("ap_fallback_s", K_U32, ap_fallback_s, APP_MIN_AP_FALLBACK_S, APP_MAX_AP_FALLBACK_S),
    APP_KEY("interval_s", K_U32, interval_s, APP_MIN_INTERVAL_S, APP_MAX_INTERVAL_S),
    APP_KEY("pm_period_m", K_U8, pm_period_m, APP_MIN_PM_PERIOD_M, APP_MAX_PM_PERIOD_M),
    APP_KEY("warmup_s", K_U32, warmup_s, APP_MIN_WARMUP_S, APP_MAX_WARMUP_S),
    APP_KEY("frames", K_U8, frames, APP_MIN_FRAMES, APP_MAX_FRAMES),
    APP_KEY("sample_max_s", K_U32, sample_max_s, APP_MIN_SAMPLE_MAX_S, APP_MAX_SAMPLE_MAX_S),
    APP_KEY("rh_flag", K_F32, rh_flag, APP_MIN_RH, APP_MAX_RH),
    APP_KEY("sps_clean_d", K_U8, sps_clean_d, APP_MIN_SPS_CLEAN_D, APP_MAX_SPS_CLEAN_D),
    APP_KEY_RESTART("bsec_mode", K_U8, bsec_mode, 0, 1),
    APP_KEY("t_offset", K_F32, t_offset, APP_MIN_T_OFFSET, APP_MAX_T_OFFSET),
    APP_KEY("co2_mode", K_U8, co2_mode, 0, 1),
    APP_KEY("co2_asc", K_U8, co2_asc, 0, 1),
    APP_KEY("co2_ref_ppm", K_U32, co2_ref_ppm, APP_MIN_CO2_REF_PPM, APP_MAX_CO2_REF_PPM),
    APP_KEY("co2_alt_m", K_U32, co2_alt_m, APP_MIN_CO2_ALT_M, APP_MAX_CO2_ALT_M),
};
static const size_t KEY_COUNT = sizeof(KEYS) / sizeof(KEYS[0]);

static const cfg_key_t *find_key(const char *name)
{
  for (size_t i = 0; i < KEY_COUNT; i++)
    if (strcmp(KEYS[i].name, name) == 0)
      return &KEYS[i];
  return NULL;
}

static double num_get(const cfg_key_t *k)
{
  switch (k->type)
  {
  case K_U32:
    return *(const uint32_t *)k->ptr;
  case K_U8:
    return *(const uint8_t *)k->ptr;
  case K_F32:
    return *(const float *)k->ptr;
  default:
    return 0;
  }
}

static void num_set(const cfg_key_t *k, double v)
{
  switch (k->type)
  {
  case K_U32:
    *(uint32_t *)k->ptr = (uint32_t)v;
    break;
  case K_U8:
    *(uint8_t *)k->ptr = (uint8_t)v;
    break;
  case K_F32:
    *(float *)k->ptr = (float)v;
    break;
  default:
    break;
  }
}

// The SPS30 has to warm up (and clean its fan, when due) and sample before the slot, and the
// next cycle may start that much before its own slot: all of it must fit inside one interval.
static uint32_t lead_s(const app_cfg_t *c)
{
  return c->warmup_s + c->sample_max_s + (APP_LEAD_MARGIN_MS + 999) / 1000 +
         (c->sps_clean_d ? APP_SPS_CLEAN_S : 0);
}

// PM slots are every pm_period_m minutes: a whole number of intervals.
static bool pm_period_fits(const app_cfg_t *c)
{
  return c->interval_s && (c->pm_period_m * 60UL) % c->interval_s == 0;
}

// Stored values from older firmware: clamp into the current limits. false: something changed.
static bool clamp_stored(void)
{
  bool ok = true;
  for (size_t i = 0; i < KEY_COUNT; i++)
  {
    const cfg_key_t *k = &KEYS[i];
    if (k->type == K_STR)
      continue;
    double v = num_get(k);
    if (!(v >= k->min)) // also catches NaN
      v = k->min;
    else if (v > k->max)
      v = k->max;
    else
      continue;
    num_set(k, v);
    ok = false;
  }
  if (lead_s(&s_app_edit) >= s_app_edit.interval_s)
  {
    s_app_edit.warmup_s = APP_DEF_WARMUP_S;
    s_app_edit.sample_max_s = APP_DEF_SAMPLE_MAX_S;
    if (s_app_edit.interval_s < APP_DEF_INTERVAL_S)
      s_app_edit.interval_s = APP_DEF_INTERVAL_S;
    ok = false;
  }
  if (!pm_period_fits(&s_app_edit))
  {
    s_app_edit.interval_s = APP_DEF_INTERVAL_S;
    ok = false;
  }
  return ok;
}

static void terminate_strings(void)
{
  for (size_t i = 0; i < KEY_COUNT; i++)
    if (KEYS[i].type == K_STR)
      ((char *)KEYS[i].ptr)[KEYS[i].size - 1] = '\0';
}

static void make_device_id(void)
{
  uint8_t mac[6] = {};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(s_dev_id, sizeof(s_dev_id), "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4],
           mac[5]);
}

// ---------------- public ----------------

cfg_err_t config_init(void)
{
  cfg_err_t ret = CFG_OK;
  Preferences prefs;

  make_device_id();
  config_load_defaults();

  if (!prefs.begin(APP_NVS_NAMESPACE, false))
  {
    LOGE("cfg", "NVS not available, using defaults");
    memcpy(&s_app, &s_app_edit, sizeof(s_app));
    memcpy(&s_net, &s_net_edit, sizeof(s_net));
    s_boot_bsec_mode = s_app.bsec_mode;
    return CFG_ERR_NVS;
  }

  s_boots = prefs.getUInt("boots", 0) + 1;
  prefs.putUInt("boots", s_boots);

  const uint16_t ver = prefs.getUShort("ver", 0);
  const size_t app_len = prefs.getBytesLength("app");
  // The network part only grows at its end: a shorter stored copy is an older layout, read as far
  // as it goes (the newer fields keep their defaults).
  const size_t net_len = prefs.getBytesLength("net");
  const bool net_ok = net_len >= offsetof(net_cfg_t, ap_pass) && net_len <= sizeof(s_net_edit);
  if (ver == APP_CFG_VERSION && app_len == sizeof(s_app_edit) && net_ok)
  {
    prefs.getBytes("app", &s_app_edit, sizeof(s_app_edit));
    prefs.getBytes("net", &s_net_edit, net_len);
    if (net_len < sizeof(s_net_edit))
      LOGI("cfg", "network settings from older firmware, new ones at their defaults");
    terminate_strings();
    LOGI("cfg", "loaded from NVS (boot %lu)", (unsigned long)s_boots);
  }
  else
  {
    LOGI("cfg", "no stored settings for this version, using defaults (boot %lu)", (unsigned long)s_boots);
  }
  prefs.end();

  if (!clamp_stored())
  {
    LOGW("cfg", "stored values out of range, corrected");
    ret = CFG_ERR_CORRECTED;
  }
  memcpy(&s_app, &s_app_edit, sizeof(s_app));
  memcpy(&s_net, &s_net_edit, sizeof(s_net));
  s_boot_bsec_mode = s_app.bsec_mode;
  LOGI("cfg", "device id %s", s_dev_id);
  return ret;
}

const app_cfg_t *config_app(void)
{
  return &s_app;
}

const net_cfg_t *config_net(void)
{
  return &s_net;
}

const char *config_device_id(void)
{
  return s_dev_id;
}

uint32_t config_boot_count(void)
{
  return s_boots;
}

void config_load_defaults(void)
{
  memcpy(&s_app_edit, &APP_CFG_DEFAULT, sizeof(s_app_edit));
  memcpy(&s_net_edit, &NET_CFG_DEFAULT, sizeof(s_net_edit));
}

void config_snapshot(void)
{
  memcpy(&s_app_snap, &s_app_edit, sizeof(s_app_snap));
  memcpy(&s_net_snap, &s_net_edit, sizeof(s_net_snap));
}

void config_restore(void)
{
  memcpy(&s_app_edit, &s_app_snap, sizeof(s_app_edit));
  memcpy(&s_net_edit, &s_net_snap, sizeof(s_net_edit));
}

bool config_pending(void)
{
  return memcmp(&s_net, &s_net_edit, sizeof(s_net)) != 0 || s_app.bsec_mode != s_boot_bsec_mode;
}

uint32_t config_app_generation(void)
{
  return s_app_gen;
}

uint32_t config_net_generation(void)
{
  return s_net_gen;
}

cfg_err_t config_set(const char *key, const char *value)
{
  const cfg_key_t *k = find_key(key);
  if (!k)
    return CFG_ERR_KEY;

  if (k->type == K_STR)
  {
    if (strlen(value) >= k->size)
      return CFG_ERR_VALUE;
    strncpy((char *)k->ptr, value, k->size); // zero-fills the rest: edits compare cleanly
    return CFG_OK;
  }

  char *end = NULL;
  double v;
  if (k->type == K_F32)
    v = strtod(value, &end);
  else
    v = (double)strtoul(value, &end, 10);
  if (end == value || *end || !isfinite(v) || (k->type != K_F32 && value[0] == '-'))
    return CFG_ERR_VALUE;
  if (v < k->min || v > k->max)
    return CFG_ERR_RANGE;
  num_set(k, v);
  return CFG_OK;
}

cfg_err_t config_check(const char **key, char *msg, size_t cap)
{
  const app_cfg_t *c = &s_app_edit;
  const uint32_t lead = lead_s(c);
  if (lead >= c->interval_s)
  {
    // Report it on the value that was changed.
    if (c->interval_s != s_app.interval_s)
    {
      *key = "interval_s";
      snprintf(msg, cap, "must be longer than warmup_s + sample_max_s + %u s%s (%lu s)",
               (unsigned)((APP_LEAD_MARGIN_MS + 999) / 1000), c->sps_clean_d ? " + fan cleaning" : "",
               (unsigned long)lead);
    }
    else
    {
      *key = c->warmup_s != s_app.warmup_s       ? "warmup_s"
             : c->sample_max_s != s_app.sample_max_s ? "sample_max_s"
                                                    : "sps_clean_d";
      snprintf(msg, cap, "warmup_s + sample_max_s + %u s%s must be shorter than interval_s (%lu s)",
               (unsigned)((APP_LEAD_MARGIN_MS + 999) / 1000), c->sps_clean_d ? " + fan cleaning" : "",
               (unsigned long)c->interval_s);
    }
    return CFG_ERR_RANGE;
  }
  if (!pm_period_fits(c))
  {
    *key = c->interval_s != s_app.interval_s ? "interval_s" : "pm_period_m";
    snprintf(msg, cap, "pm_period_m (%u min) must be a whole number of intervals (%lu s)", c->pm_period_m,
             (unsigned long)c->interval_s);
    return CFG_ERR_RANGE;
  }
  const size_t ap = strlen(s_net_edit.ap_pass);
  if (ap < 8 || ap > 63)
  {
    *key = "ap_pass";
    snprintf(msg, cap, "must have 8 to 63 characters");
    return CFG_ERR_RANGE;
  }
  return CFG_OK;
}

static cfg_err_t nvs_write(const app_cfg_t *app, const net_cfg_t *net)
{
  Preferences prefs;
  if (!prefs.begin(APP_NVS_NAMESPACE, false))
    return CFG_ERR_NVS;
  bool ok = prefs.putBytes("app", app, sizeof(*app)) == sizeof(*app) &&
            prefs.putBytes("net", net, sizeof(*net)) == sizeof(*net) &&
            prefs.putUShort("ver", APP_CFG_VERSION) == sizeof(uint16_t);
  prefs.end();
  return ok ? CFG_OK : CFG_ERR_NVS;
}

cfg_err_t config_save(void)
{
  const char *key;
  char msg[8];
  if (config_check(&key, msg, sizeof(msg)) != CFG_OK)
    return CFG_ERR_RANGE;
  cfg_err_t err = nvs_write(&s_app_edit, &s_net_edit);
  if (err != CFG_OK)
    return err;

  // Measurement settings take effect now; the network part after a restart.
  if (memcmp(&s_app, &s_app_edit, sizeof(s_app)) != 0)
  {
    memcpy(&s_app, &s_app_edit, sizeof(s_app));
    s_app_gen++;
  }
  // So do the hotspot settings (the other network ones wait for a restart).
  if (strcmp(s_net.ap_pass, s_net_edit.ap_pass) != 0 || s_net.ap_fallback_s != s_net_edit.ap_fallback_s)
  {
    memcpy(s_net.ap_pass, s_net_edit.ap_pass, sizeof(s_net.ap_pass));
    s_net.ap_fallback_s = s_net_edit.ap_fallback_s;
    s_net_gen++;
  }
  return CFG_OK;
}

cfg_err_t config_store_wifi(const char *ssid, const char *pass)
{
  if (strlen(ssid) >= sizeof(s_net.wifi_ssid) || strlen(pass) >= sizeof(s_net.wifi_pass))
    return CFG_ERR_VALUE;
  strncpy(s_net.wifi_ssid, ssid, sizeof(s_net.wifi_ssid));
  strncpy(s_net.wifi_pass, pass, sizeof(s_net.wifi_pass));
  strncpy(s_net_edit.wifi_ssid, ssid, sizeof(s_net_edit.wifi_ssid));
  strncpy(s_net_edit.wifi_pass, pass, sizeof(s_net_edit.wifi_pass));
  // The running measurement settings, not unsaved edits of them.
  return nvs_write(&s_app, &s_net_edit);
}

cfg_err_t config_erase(void)
{
  Preferences prefs;
  if (!prefs.begin(APP_NVS_NAMESPACE, false))
    return CFG_ERR_NVS;
  // The boot counter stays: it is a diagnostic, not a setting.
  prefs.remove("app");
  prefs.remove("net");
  prefs.remove("ver");
  prefs.end();
  config_load_defaults();
  return CFG_OK;
}

int config_key_index(const char *name)
{
  const cfg_key_t *k = find_key(name);
  return k ? (int)(k - KEYS) : -1;
}

size_t config_key_count(void)
{
  return KEY_COUNT;
}

bool config_key(size_t i, cfg_key_info_t *out, char *value, size_t cap)
{
  if (i >= KEY_COUNT || cap == 0)
    return false;
  const cfg_key_t *k = &KEYS[i];
  out->name = k->name;
  out->secret = k->secret;
  out->live = k->live;
  out->min = k->min;
  out->max = k->max;
  out->max_len = k->type == K_STR ? k->size - 1 : 0;
  out->set = true;
  value[0] = '\0';
  switch (k->type)
  {
  case K_STR:
    out->type = CFG_TYPE_STR;
    out->set = ((const char *)k->ptr)[0] != '\0';
    if (!k->secret)
      snprintf(value, cap, "%s", (const char *)k->ptr);
    break;
  case K_U32:
    out->type = CFG_TYPE_INT;
    snprintf(value, cap, "%lu", (unsigned long)*(const uint32_t *)k->ptr);
    break;
  case K_U8:
    out->type = CFG_TYPE_INT;
    snprintf(value, cap, "%u", *(const uint8_t *)k->ptr);
    break;
  case K_F32:
    out->type = CFG_TYPE_FLOAT;
    snprintf(value, cap, "%g", *(const float *)k->ptr);
    break;
  }
  return true;
}

void config_print(void)
{
  Serial.printf("device id %s, boot %lu%s\n", s_dev_id, (unsigned long)s_boots,
                config_pending() ? ", saved network / BSEC settings apply after reboot" : "");
  for (size_t i = 0; i < KEY_COUNT; i++)
  {
    const cfg_key_t *k = &KEYS[i];
    switch (k->type)
    {
    case K_STR:
      if (k->secret)
        Serial.printf("  %-18s %s\n", k->name, ((const char *)k->ptr)[0] ? "(set)" : "(empty)");
      else
        Serial.printf("  %-18s \"%s\"\n", k->name, (const char *)k->ptr);
      break;
    case K_U32:
      Serial.printf("  %-18s %lu\n", k->name, (unsigned long)*(const uint32_t *)k->ptr);
      break;
    case K_U8:
      Serial.printf("  %-18s %u\n", k->name, *(const uint8_t *)k->ptr);
      break;
    case K_F32:
      Serial.printf("  %-18s %.2f\n", k->name, *(const float *)k->ptr);
      break;
    }
  }
}
