#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include "App.h"
#include "AppAqiPoint.h"
#include "AppBatReader.h"
#include "AppConfig.h"
#include "AppConsole.h"
#include "AppLog.h"
#include "AppMeasCycle.h"
#include "AppNet.h"
#include "AppSensors.h"
#include "AppStatusLed.h"
#include "AppUplink.h"
#include "AppWeb.h"
#include "Board.h"
#include "OtaGuard.h"

static SemaphoreHandle_t s_lock;
static OtaGuard s_ota;
static uint32_t s_sync_seen;
static uint32_t s_cfg_gen;
static uint32_t s_net_gen;
static bool s_factory_req;
static uint32_t s_factory_ms; // 0: not started

static void factory_reset_run(void)
{
  const uint32_t now = millis();
  if (!s_factory_ms)
  {
    s_factory_ms = now ? now : 1;
    LOGW("app", "factory reset: deleting stored settings (cached points are kept)");
    if (config_erase() != CFG_OK)
      LOGE("app", "factory reset: settings could not be deleted");
    return;
  }
  if (now - s_factory_ms < APP_REBOOT_DELAY_MS)
    return; // let the HTTP answer go out
  LOGW("app", "factory reset done, restarting");
  Serial.flush();
  ESP.restart();
}

static void update_check(void)
{
  OtaGuard::State before = s_ota.state();
  s_ota.run(net_is_up());
  if (before == OtaGuard::State::Pending && s_ota.state() == OtaGuard::State::Confirmed)
    LOGI("update", "firmware %s confirmed", APP_FW_VERSION);
}

app_err_t app_init(void)
{
  app_err_t ret = APP_OK;

  s_lock = xSemaphoreCreateMutex();
  status_led_init();

  if (config_init() != CFG_OK)
    ret = APP_ERR_CFG;

  if (sensors_init(config_app()) != SENS_OK)
    ret = APP_ERR_SENSOR;

  battery_init(BOARD_VBAT_PIN, BOARD_VBAT_DIVIDER);
  LOGI("bat", "%.2f V", battery_read_v());

  net_init(config_net(), config_device_id());

  if (uplink_init(config_net(), config_device_id()) != UPL_OK)
    ret = APP_ERR_UPLINK;

  cycle_init(config_app());

  if (web_init() != WEB_OK)
    ret = APP_ERR_WEB;

  s_ota.begin(APP_OTA_CONFIRM_S * 1000UL, APP_OTA_GIVEUP_S * 1000UL);
  if (s_ota.state() == OtaGuard::State::Pending)
    LOGW("update", "new firmware %s on trial: kept after %u s of Wi-Fi, else rolled back", APP_FW_VERSION,
         APP_OTA_CONFIRM_S);
  return ret;
}

void app_run(void)
{
  aqi_point_t p;

  app_lock(portMAX_DELAY);
  sensors_run();
  net_run();

  // Re-align the schedule to the wall clock on every NTP sync (first one included).
  uint32_t syncs = net_sync_count();
  if (syncs != s_sync_seen && net_time_valid())
  {
    s_sync_seen = syncs;
    cycle_align_to_clock(net_epoch_ms());
  }

  // Measurement settings saved from the web page or console: the cycle takes them between cycles.
  uint32_t gen = config_app_generation();
  if (gen != s_cfg_gen)
  {
    s_cfg_gen = gen;
    cycle_apply_config(config_app());
    sensors_apply_config(config_app());
  }
  // Hotspot settings apply at once too.
  uint32_t net_gen = config_net_generation();
  if (net_gen != s_net_gen)
  {
    s_net_gen = net_gen;
    net_apply_ap(config_net());
  }

  cycle_run();
  if (cycle_take_point(&p))
  {
    aqi_point_print(&p);
    // CO2 calibration session: the node is outdoors / at a window, so the point is not room air.
    // Shown on the page, never uploaded or cached.
    if (co2_cal_session_active())
    {
      co2_cal_point_dropped();
      LOGI("app", "point #%lu discarded: CO2 calibration session", (unsigned long)p.seq);
    }
    else
    {
      uplink_submit(&p);
    }
    web_point(&p);
  }
  uplink_run();
  console_run();
  update_check();
  if (s_factory_req)
    factory_reset_run();

  status_led_set(cycle_active());
  app_unlock();

  web_run(); // takes the lock itself when it needs app state
}

bool app_lock(uint32_t timeout_ms)
{
  TickType_t ticks = timeout_ms == portMAX_DELAY ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
  return s_lock && xSemaphoreTake(s_lock, ticks) == pdTRUE;
}

void app_unlock(void)
{
  xSemaphoreGive(s_lock);
}

const char *app_update_state(void)
{
  return OtaGuard::stateName(s_ota.state());
}

void app_request_measure(void)
{
  cycle_request_measure();
}

void app_request_factory_reset(void)
{
  s_factory_req = true;
}

void app_print_status(void)
{
  Serial.println("==== status ====");
  Serial.printf("fw %s, uptime %.1f s, heap free %lu B, min %lu B, vbat %.2f V\n", APP_FW_VERSION,
                millis() / 1000.0f, (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMinFreeHeap(),
                battery_read_v());
  Serial.printf("firmware update check: %s\n", app_update_state());
  net_print_status();
  uplink_print_status();
  sensors_print_status();
  cycle_print_status();
}
