#include <Arduino.h>

#include "AppConfig.h"
#include "AppLog.h"
#include "AppNet.h"
#include "NetManager.h"
#include "TimeSync.h"

static NetManager s_net;
static TimeSync s_time;
static char s_hostname[24];
static char s_ap_ssid[NetManager::kSsidMax + 1];
static const net_cfg_t *s_cfg;

static bool s_was_up;
static bool s_was_ap;
static bool s_was_valid;

// Requests from web handlers (app lock held), carried out by net_run().
static bool s_scan_req;
static bool s_join_req;
static int8_t s_ap_req = -1; // -1 none, 0 automatic, 1 forced on
static char s_join_ssid[NetManager::kSsidMax + 1];
static char s_join_pass[NetManager::kPassMax + 1];

static net_scan_state_t s_scan;
static uint32_t s_scan_done_ms;
static net_ap_t s_aps[APP_WIFI_SCAN_MAX];
static size_t s_ap_count;

static net_join_state_t s_join;
static const char *s_join_err = "";

// One entry per name (the strongest), strongest first; hidden networks left out.
static void take_scan_results(void)
{
  s_ap_count = 0;
  NetManager::Network n;
  for (int16_t i = 0; i < s_net.scanCount(); i++)
  {
    if (!s_net.scanResult(i, n) || !n.ssid[0])
      continue;
    size_t k = 0;
    while (k < s_ap_count && strcmp(s_aps[k].ssid, n.ssid) != 0)
      k++;
    if (k < s_ap_count)
    {
      if (n.rssi <= s_aps[k].rssi)
        continue;
    }
    else if (s_ap_count < APP_WIFI_SCAN_MAX)
    {
      k = s_ap_count++;
    }
    else
    {
      // full: replace the weakest if this one is stronger
      size_t w = 0;
      for (size_t j = 1; j < s_ap_count; j++)
        if (s_aps[j].rssi < s_aps[w].rssi)
          w = j;
      if (n.rssi <= s_aps[w].rssi)
        continue;
      k = w;
    }
    strlcpy(s_aps[k].ssid, n.ssid, sizeof(s_aps[k].ssid));
    s_aps[k].rssi = n.rssi;
    s_aps[k].channel = n.channel;
    s_aps[k].auth = (uint8_t)n.auth;
  }
  for (size_t i = 1; i < s_ap_count; i++) // insertion sort, strongest first
  {
    net_ap_t t = s_aps[i];
    size_t j = i;
    for (; j > 0 && s_aps[j - 1].rssi < t.rssi; j--)
      s_aps[j] = s_aps[j - 1];
    s_aps[j] = t;
  }
  s_net.scanClear();
}

static void run_requests(void)
{
  if (s_ap_req >= 0)
  {
    s_net.setApForced(s_ap_req == 1);
    LOGI("net", "setup hotspot %s", s_ap_req ? "turned on (stays on until turned off or restart)" : "back to automatic");
    s_ap_req = -1;
  }

  if (s_scan_req)
  {
    s_scan_req = false;
    if (!s_net.startScan())
      s_scan = NET_SCAN_FAILED;
  }
  if (s_scan == NET_SCAN_RUNNING)
  {
    NetManager::Scan st = s_net.scanState();
    if (st == NetManager::Scan::Done)
    {
      take_scan_results();
      s_scan = NET_SCAN_DONE;
      s_scan_done_ms = millis();
      LOGI("net", "scan: %u network(s)", (unsigned)s_ap_count);
    }
    else if (st == NetManager::Scan::Failed)
    {
      s_scan = NET_SCAN_FAILED;
      s_scan_done_ms = millis();
      LOGW("net", "scan failed");
    }
  }

  if (s_join_req)
  {
    s_join_req = false;
    if (!s_net.join(s_join_ssid, s_join_pass, APP_WIFI_JOIN_TIMEOUT_S * 1000UL))
    {
      s_join = NET_JOIN_FAILED;
      s_join_err = "busy";
      memset(s_join_pass, 0, sizeof(s_join_pass));
    }
    else
    {
      LOGI("net", "trying \"%s\"", s_join_ssid);
    }
  }
  if (s_join == NET_JOIN_TRYING)
  {
    NetManager::Join st = s_net.joinState();
    if (st == NetManager::Join::Ok)
    {
      s_join = NET_JOIN_OK;
      const bool saved = config_store_wifi(s_join_ssid, s_join_pass) == CFG_OK;
      LOGI("net", "joined \"%s\"%s", s_join_ssid, saved ? ", saved" : ", saving FAILED");
      memset(s_join_pass, 0, sizeof(s_join_pass));
    }
    else if (st == NetManager::Join::Failed)
    {
      s_join = NET_JOIN_FAILED;
      s_join_err = NetManager::joinErrorName(s_net.joinError());
      LOGW("net", "could not join \"%s\": %s (reason %u), back to \"%s\"", s_join_ssid, s_join_err,
           s_net.joinReason(), s_net.ssid());
      memset(s_join_pass, 0, sizeof(s_join_pass));
    }
  }
}

// AQI-<loc>-<MAC6>: tells nodes apart when several are in setup mode. The location tag is cut
// to fit 32 characters; characters other than letters, digits, '-' and '_' become '-'.
static void make_ap_ssid(const char *loc, const char *dev_id)
{
  char tag[NetManager::kSsidMax + 1] = {};
  const size_t tag_max = NetManager::kSsidMax - strlen(APP_AP_SSID_PREFIX) - 1 - 6;
  size_t n = 0;
  for (const char *p = loc; *p && n < tag_max; p++)
  {
    const char c = *p;
    const bool ok = isalnum((unsigned char)c) || c == '-' || c == '_';
    if (ok)
      tag[n++] = c;
    else if (n > 0 && tag[n - 1] != '-')
      tag[n++] = '-';
  }
  while (n > 0 && tag[n - 1] == '-')
    tag[--n] = '\0';

  char mac6[7];
  for (int i = 0; i < 6; i++)
    mac6[i] = (char)toupper((unsigned char)dev_id[6 + i]);
  mac6[6] = '\0';
  if (n)
    snprintf(s_ap_ssid, sizeof(s_ap_ssid), "%s%s-%s", APP_AP_SSID_PREFIX, tag, mac6);
  else
    snprintf(s_ap_ssid, sizeof(s_ap_ssid), "%s%s", APP_AP_SSID_PREFIX, mac6);
}

void net_init(const net_cfg_t *cfg, const char *dev_id)
{
  s_cfg = cfg;
  snprintf(s_hostname, sizeof(s_hostname), "%s%s", APP_HOSTNAME_PREFIX, dev_id + 6);
  make_ap_ssid(cfg->loc, dev_id);

  NetManager::Config nc = {
      .ssid = cfg->wifi_ssid,
      .pass = cfg->wifi_pass,
      .hostname = s_hostname,
      .apSsid = s_ap_ssid,
      .apPass = cfg->ap_pass,
      .apFallbackMs = cfg->ap_fallback_s * 1000UL,
      .apCloseDelayMs = APP_AP_CLOSE_DELAY_S * 1000UL,
      .retryMs = APP_WIFI_RETRY_S * 1000UL,
      .apClientRetryMs = APP_WIFI_RETRY_AP_CLIENTS_S * 1000UL,
      .httpPort = APP_WEB_PORT,
  };
  s_net.begin(nc);
  s_time.begin(cfg->ntp_server[0] ? cfg->ntp_server : APP_DEF_NTP_SERVER, APP_NTP_FALLBACK,
               APP_CLOCK_VALID_EPOCH, APP_NTP_SYNC_S * 1000UL);

  if (cfg->wifi_ssid[0])
    LOGI("net", "hostname %s, hotspot \"%s\", connecting to \"%s\"", s_hostname, s_ap_ssid, cfg->wifi_ssid);
  else
    LOGW("net", "no Wi-Fi configured: use the setup hotspot or `set wifi_ssid ...`");
}

void net_run(void)
{
  s_net.run();
  run_requests();

  bool up = s_net.connected();
  if (up != s_was_up)
  {
    if (up)
      LOGI("net", "connected, ip %s, rssi %d dBm", s_net.ip().toString().c_str(), s_net.rssi());
    else
      LOGW("net", "Wi-Fi lost");
    s_was_up = up;
  }

  bool ap = s_net.apActive();
  if (ap != s_was_ap)
  {
    if (ap)
      LOGI("net", "setup hotspot \"%s\" up, ip %s", s_ap_ssid, s_net.apIp().toString().c_str());
    else
      LOGI("net", "setup hotspot closed");
    s_was_ap = ap;
  }

  bool valid = s_time.valid();
  if (valid && !s_was_valid)
  {
    time_t t = (time_t)s_time.now();
    struct tm tm;
    gmtime_r(&t, &tm);
    LOGI("time", "clock set: %04d-%02d-%02d %02d:%02d:%02d UTC", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
         tm.tm_hour, tm.tm_min, tm.tm_sec);
  }
  s_was_valid = valid;
}

void net_status(net_status_t *out)
{
  out->up = s_net.connected();
  out->ssid = s_net.ssid();
  snprintf(out->ip, sizeof(out->ip), "%s", out->up ? s_net.ip().toString().c_str() : "");
  out->rssi = s_net.rssi();
  out->channel = out->up ? (uint8_t)WiFi.channel() : 0;
  out->connects = s_net.connects();
  out->down_ms = out->up ? 0 : millis() - s_net.downSinceMs();
  out->ap = s_net.apActive();
  out->ap_forced = s_net.apForced();
  out->ap_close_ms = s_net.apCloseInMs();
  snprintf(out->ap_ip, sizeof(out->ap_ip), "%s", out->ap ? s_net.apIp().toString().c_str() : "");
  out->ap_clients = out->ap ? WiFi.softAPgetStationNum() : 0;
  out->time_valid = s_time.valid();
  out->epoch = s_time.now();
  out->syncs = s_time.syncCount();
  const TimeSync::Source src = s_time.source();
  out->time_source = src == TimeSync::Source::Ntp ? "ntp" : src == TimeSync::Source::Manual ? "manual" : "";
  out->last_sync = s_time.lastSyncEpoch();
}

const char *net_hostname(void)
{
  return s_hostname;
}

void net_apply_ap(const net_cfg_t *cfg)
{
  const bool restart = s_net.setAp(cfg->ap_pass, cfg->ap_fallback_s * 1000UL);
  LOGI("net", "hotspot settings applied%s", restart ? ", hotspot restarts with the new password" : "");
}

const char *net_ap_ssid(void)
{
  return s_ap_ssid;
}

void net_print_status(void)
{
  if (s_net.connected())
    Serial.printf("wifi connected to \"%s\", ip %s, rssi %d dBm, connects %lu\n", s_net.ssid(),
                  s_net.ip().toString().c_str(), s_net.rssi(), (unsigned long)s_net.connects());
  else
    Serial.printf("wifi down for %lu s (\"%s\")\n", (unsigned long)((millis() - s_net.downSinceMs()) / 1000),
                  s_net.ssid());
  if (s_net.apActive())
    Serial.printf("setup hotspot \"%s\" at %s\n", s_ap_ssid, s_net.apIp().toString().c_str());
  Serial.printf("clock %s, ntp \"%s\", syncs %lu\n", s_time.valid() ? "set" : "NOT SET",
                s_cfg->ntp_server, (unsigned long)s_time.syncCount());
}

net_err_t net_scan_request(void)
{
  if (s_scan == NET_SCAN_RUNNING || s_join == NET_JOIN_TRYING)
    return NET_ERR_BUSY;
  s_scan_req = true;
  s_scan = NET_SCAN_RUNNING;
  return NET_OK;
}

net_scan_state_t net_scan_state(uint32_t *age_ms)
{
  if (age_ms)
    *age_ms = s_scan_done_ms ? millis() - s_scan_done_ms : 0;
  return s_scan;
}

size_t net_scan_count(void)
{
  return s_scan == NET_SCAN_IDLE ? 0 : s_ap_count;
}

const net_ap_t *net_scan_get(size_t i)
{
  return i < net_scan_count() ? &s_aps[i] : NULL;
}

const char *net_auth_name(uint8_t auth)
{
  switch ((wifi_auth_mode_t)auth)
  {
  case WIFI_AUTH_OPEN:
    return "open";
  case WIFI_AUTH_OWE:
    return "owe";
  case WIFI_AUTH_WEP:
    return "wep";
  case WIFI_AUTH_WPA_PSK:
    return "wpa";
  case WIFI_AUTH_WPA2_PSK:
  case WIFI_AUTH_WPA_WPA2_PSK:
    return "wpa2";
  case WIFI_AUTH_WPA2_WPA3_PSK:
    return "wpa2/wpa3";
  case WIFI_AUTH_WPA3_PSK:
  case WIFI_AUTH_WPA3_EXT_PSK:
  case WIFI_AUTH_WPA3_EXT_PSK_MIXED_MODE:
    return "wpa3";
  case WIFI_AUTH_ENTERPRISE:
  case WIFI_AUTH_WPA3_ENT_192:
  case WIFI_AUTH_WPA3_ENTERPRISE:
  case WIFI_AUTH_WPA2_WPA3_ENTERPRISE:
  case WIFI_AUTH_WPA_ENTERPRISE:
    return "enterprise";
  default:
    return "other";
  }
}

bool net_auth_supported(uint8_t auth)
{
  // The station needs WPA2 or better when a password is given (core default threshold);
  // enterprise (802.1X) logins are not configured.
  switch ((wifi_auth_mode_t)auth)
  {
  case WIFI_AUTH_OPEN:
  case WIFI_AUTH_OWE:
  case WIFI_AUTH_WPA2_PSK:
  case WIFI_AUTH_WPA_WPA2_PSK:
  case WIFI_AUTH_WPA2_WPA3_PSK:
  case WIFI_AUTH_WPA3_PSK:
  case WIFI_AUTH_WPA3_EXT_PSK:
  case WIFI_AUTH_WPA3_EXT_PSK_MIXED_MODE:
    return true;
  default:
    return false;
  }
}

net_err_t net_join_request(const char *ssid, const char *pass)
{
  const size_t sl = strlen(ssid), pl = strlen(pass);
  if (sl == 0 || sl > NetManager::kSsidMax || (pl > 0 && pl < 8) || pl > NetManager::kPassMax)
    return NET_ERR_VALUE;
  if (s_scan == NET_SCAN_RUNNING || s_join == NET_JOIN_TRYING)
    return NET_ERR_BUSY;
  strlcpy(s_join_ssid, ssid, sizeof(s_join_ssid));
  strlcpy(s_join_pass, pass, sizeof(s_join_pass));
  s_join_req = true;
  s_join = NET_JOIN_TRYING;
  s_join_err = "";
  return NET_OK;
}

void net_join_status(net_join_t *out)
{
  out->state = s_join;
  out->ssid = s_join_ssid;
  out->error = s_join == NET_JOIN_FAILED ? s_join_err : "";
  out->reason = s_join == NET_JOIN_IDLE ? 0 : s_net.joinReason();
  out->elapsed_ms = s_join_req ? 0 : s_net.joinElapsedMs();
}


void net_ap_request(bool on)
{
  s_ap_req = on ? 1 : 0;
}

bool net_is_up(void)
{
  return s_net.connected();
}

int8_t net_rssi(void)
{
  return s_net.rssi();
}

net_err_t net_time_set(uint64_t epoch_ms, bool force, int32_t *offset_ms, bool *applied)
{
  static const uint64_t MAX_MS = 4102444800ULL * 1000; // 2100-01-01
  *applied = false;
  if (epoch_ms > MAX_MS || epoch_ms / 1000 < APP_CLOCK_VALID_EPOCH)
    return NET_ERR_VALUE;
  const uint64_t before = s_time.nowMs();
  const int64_t off = before ? (int64_t)before - (int64_t)epoch_ms : 0;
  *offset_ms = off > INT32_MAX ? INT32_MAX : off < INT32_MIN ? INT32_MIN : (int32_t)off;

  const int64_t drift = off < 0 ? -off : off;
  if (!force && before && drift <= (int64_t)APP_CLOCK_DRIFT_MAX_S * 1000)
  {
    LOGD("time", "browser time %+.1f s from ours: kept ours", -off / 1000.0);
    return NET_OK;
  }
  if (!s_time.set(epoch_ms))
    return NET_ERR_VALUE;
  *applied = true;
  if (before)
    LOGI("time", "clock set from a browser, it was off by %+.1f s", off / 1000.0);
  else
    LOGI("time", "clock set from a browser (was not set)");
  return NET_OK;
}

bool net_time_valid(void)
{
  return s_time.valid();
}

uint32_t net_epoch(void)
{
  return s_time.now();
}

uint64_t net_epoch_ms(void)
{
  return s_time.nowMs();
}

uint32_t net_ms_to_epoch(uint32_t millis_value)
{
  return s_time.msToEpoch(millis_value);
}

uint32_t net_sync_count(void)
{
  return s_time.syncCount();
}
