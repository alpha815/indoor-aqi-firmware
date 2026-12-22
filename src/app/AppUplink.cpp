#include <Arduino.h>
#include <LittleFS.h>
#include <esp_timer.h>

#include "AppAqiCodec.h"
#include "AppConfig.h"
#include "AppLog.h"
#include "AppNet.h"
#include "AppSensors.h"
#include "AppUplink.h"
#include "InfluxLite.h"
#include "PointCache.h"
#include "Uplink.h"

static InfluxLite s_db;
static PointCache s_cache;
static Uplink s_up;
static aqi_tags_t s_tags;
static bool s_task_ok;
static bool s_cache_ok;

// points waiting for the clock
static aqi_point_t s_unsynced[APP_UNSYNCED_MAX];
static uint16_t s_unsynced_n;
static uint32_t s_unsynced_dropped;

static uint32_t s_air_sent;

// last seen stats, for logging changes
static uint32_t s_seen_errors;
static uint32_t s_seen_ok_ms;
static uint32_t s_seen_dropped;

static size_t to_line(const uint8_t *rec, size_t len, char *out, size_t cap)
{
  return aqi_record_to_line(rec, len, &s_tags, out, cap);
}

static void submit_record(const uint8_t *rec, size_t len)
{
  if (!s_task_ok || !s_up.submit(rec, len))
    LOGW("uplink", "queue full or task down, record lost");
}

static void send_health(void)
{
  sens_status_t ss;
  sensors_status(&ss);
  aqi_health_t h = {
      .ts = net_epoch(),
      .rssi = net_rssi(),
      .heap = ESP.getFreeHeap(),
      .heap_min = ESP.getMinFreeHeap(),
      .uptime_s = (uint32_t)(esp_timer_get_time() / 1000000),
      .cache_records = s_up.stats().cache.records,
      .boot = config_boot_count(),
      .sps_st = ss.sps_present ? ss.sps_status : AQI_SPS_ST_NONE,
      .sens_rst = ss.power_cycles,
      .co2_cal = ss.frc_ts,
      .co2_asc = ss.scd_asc,
  };
  uint8_t rec[AQI_REC_MAX];
  size_t len = aqi_encode_health(&h, rec, sizeof(rec));
  if (len)
    submit_record(rec, len);
}

static void send_air(const aqi_point_t *p)
{
  uint8_t rec[AQI_REC_MAX];
  size_t len = aqi_encode_air(p, net_ms_to_epoch(p->slot_ms), rec, sizeof(rec));
  if (len)
    submit_record(rec, len);
  if (++s_air_sent % APP_HEALTH_EVERY_N == 0)
    send_health();
}

static void log_changes(void)
{
  Uplink::Stats st = s_up.stats();

  if (st.writeErrors != s_seen_errors)
  {
    LOGW("influx", "write failed: %s, status %d %s (retry in %lu s, %lu cached)",
         InfluxLite::resultName(st.lastResult), st.lastStatus, st.lastMessage,
         (unsigned long)(st.retryInMs / 1000), (unsigned long)st.cache.records);
    s_seen_errors = st.writeErrors;
  }
  if (st.lastOkMs != s_seen_ok_ms)
  {
    LOGD("influx", "write ok in %lu ms (live %lu, from cache %lu, cached %lu)", (unsigned long)st.lastDurationMs,
         (unsigned long)st.sentLive, (unsigned long)st.sentCached, (unsigned long)st.cache.records);
    s_seen_ok_ms = st.lastOkMs;
  }
  if (st.dropped != s_seen_dropped)
  {
    LOGW("uplink", "%lu record(s) dropped in total (last status %d: %s)", (unsigned long)st.dropped,
         st.lastStatus, st.lastMessage);
    s_seen_dropped = st.dropped;
  }
}

// ---------------- public ----------------

upl_err_t uplink_init(const net_cfg_t *cfg, const char *dev_id)
{
  upl_err_t ret = UPL_OK;
  s_tags = (aqi_tags_t){.dev = dev_id, .loc = cfg->loc, .hw = APP_HW_MODEL, .fw = APP_FW_VERSION};

  if (!LittleFS.begin(true, APP_FS_BASE))
  {
    LOGE("cache", "LittleFS mount failed: no offline cache");
    ret = UPL_ERR_FS;
  }
  else if (!s_cache.begin(APP_CACHE_DIR, APP_CACHE_KB * 1024UL, APP_CACHE_SEG_KB * 1024UL))
  {
    LOGE("cache", "cache directory not usable: no offline cache");
    ret = UPL_ERR_FS;
  }
  else
  {
    s_cache_ok = true;
    PointCache::Stats cs = s_cache.stats();
    LOGI("cache", "%lu record(s) waiting, %lu of %lu KB (fs %u/%u KB used)", (unsigned long)cs.records,
         (unsigned long)(cs.bytes / 1024), (unsigned long)(cs.capacity / 1024),
         (unsigned)(LittleFS.usedBytes() / 1024), (unsigned)(LittleFS.totalBytes() / 1024));
  }

  InfluxLite::Config ic = {
      .url = cfg->ifx_url,
      .org = cfg->ifx_org,
      .bucket = cfg->ifx_bucket,
      .token = cfg->ifx_token,
      .timeoutMs = APP_INFLUX_TIMEOUT_MS,
  };
  if (s_db.begin(ic))
  {
    LOGI("influx", "%s org \"%s\" bucket \"%s\"", cfg->ifx_url, cfg->ifx_org, cfg->ifx_bucket);
  }
  else
  {
    LOGW("influx", "invalid URL \"%s\" (http://host:port): points will only be cached", cfg->ifx_url);
    ret = UPL_ERR_URL;
  }

  Uplink::Config uc = {
      .queueLen = APP_UPLINK_QUEUE_LEN,
      .taskStack = APP_UPLINK_TASK_STACK,
      .taskPrio = APP_UPLINK_TASK_PRIO,
      .taskCore = APP_UPLINK_TASK_CORE,
      .batchRecords = APP_UPLINK_BATCH_RECORDS,
      .batchBytes = APP_UPLINK_BATCH_BYTES,
      .backoffMinMs = APP_UPLINK_BACKOFF_MIN_S * 1000UL,
      .backoffMaxMs = APP_UPLINK_BACKOFF_MAX_S * 1000UL,
      .configRetryMs = APP_UPLINK_CFG_RETRY_S * 1000UL,
  };
  s_task_ok = s_up.begin(s_db, s_cache, to_line, net_is_up, uc);
  if (!s_task_ok)
  {
    LOGE("uplink", "task start failed");
    ret = UPL_ERR_TASK;
  }
  return ret;
}

void uplink_submit(const aqi_point_t *p)
{
  if (net_time_valid())
  {
    send_air(p);
    return;
  }

  if (s_unsynced_n == APP_UNSYNCED_MAX)
  {
    memmove(&s_unsynced[0], &s_unsynced[1], sizeof(s_unsynced[0]) * (APP_UNSYNCED_MAX - 1));
    s_unsynced_n--;
    s_unsynced_dropped++;
  }
  s_unsynced[s_unsynced_n++] = *p;
  LOGI("uplink", "clock not set yet, holding point (%u held)", s_unsynced_n);
}

void uplink_run(void)
{
  if (s_unsynced_n && net_time_valid())
  {
    LOGI("uplink", "clock set, sending %u held point(s)", s_unsynced_n);
    for (uint16_t i = 0; i < s_unsynced_n; i++)
      send_air(&s_unsynced[i]);
    s_unsynced_n = 0;
  }
  if (s_task_ok)
    log_changes();
}

void uplink_flush(void)
{
  s_up.requestFlush();
}

void uplink_cache_clear(void)
{
  s_up.requestClear();
}

void uplink_status(upl_status_t *out)
{
  Uplink::Stats st = s_up.stats();
  out->sent_live = st.sentLive;
  out->sent_cached = st.sentCached;
  out->to_cache = st.cachedTotal;
  out->dropped = st.dropped;
  out->write_errors = st.writeErrors;
  out->last_result = st.lastWriteMs ? InfluxLite::resultName(st.lastResult) : "";
  out->last_status = st.lastStatus;
  snprintf(out->last_message, sizeof(out->last_message), "%s", st.lastMessage);
  out->last_ok_age_ms = st.lastOkMs ? (int32_t)(millis() - st.lastOkMs) : -1;
  out->last_duration_ms = st.lastDurationMs;
  out->retry_in_ms = st.retryInMs;
  out->cache_ok = s_cache_ok;
  out->cache_records = st.cache.records;
  out->cache_bytes = st.cache.bytes;
  out->cache_capacity = st.cache.capacity;
  out->cache_dropped_full = st.cache.droppedFull;
  out->cache_dropped_corrupt = st.cache.droppedCorrupt;
  out->held = s_unsynced_n;
}

void uplink_print_status(void)
{
  Uplink::Stats st = s_up.stats();
  Serial.printf("influx last: %s, status %d %s, %lu ms; ok %lu s ago\n", InfluxLite::resultName(st.lastResult),
                st.lastStatus, st.lastMessage, (unsigned long)st.lastDurationMs,
                st.lastOkMs ? (unsigned long)((millis() - st.lastOkMs) / 1000) : 0UL);
  Serial.printf("sent live %lu, from cache %lu, to cache %lu, dropped %lu, write errors %lu, retry in %lu s\n",
                (unsigned long)st.sentLive, (unsigned long)st.sentCached, (unsigned long)st.cachedTotal,
                (unsigned long)st.dropped, (unsigned long)st.writeErrors, (unsigned long)(st.retryInMs / 1000));
  Serial.printf("cache %lu record(s), %lu/%lu KB, %lu segment(s), dropped full %lu, corrupt %lu\n",
                (unsigned long)st.cache.records, (unsigned long)(st.cache.bytes / 1024),
                (unsigned long)(st.cache.capacity / 1024), (unsigned long)st.cache.segments,
                (unsigned long)st.cache.droppedFull, (unsigned long)st.cache.droppedCorrupt);
  Serial.printf("held for clock %u (dropped %lu)\n", s_unsynced_n, (unsigned long)s_unsynced_dropped);
}
