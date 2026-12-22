#include <Arduino.h>

#include "App.h"
#include "AppConfig.h"
#include "AppConsole.h"
#include "AppSensors.h"
#include "AppUplink.h"

static char s_line[160];
static size_t s_len;

static const char *const HELP[] = {
    "m              measure now",
    "s              status",
    "cfg            show settings",
    "set KEY VALUE  change a setting (VALUE may contain spaces; empty = clear)",
    "save           check + store settings (measurement: applied now, network + bsec_mode: after reboot)",
    "defaults       reset settings to defaults (then save)",
    "cal [PPM]      CO2 forced recalibration (default co2_ref_ppm; after 3 min of measuring in steady air)",
    "clean          SPS30 fan cleaning",
    "bsec           BSEC status",
    "bsec reset     delete the stored BSEC state (IAQ calibration starts over at reboot)",
    "pwr            power-cycle the sensor rail",
    "flush          send cached records now",
    "clear          delete cached records",
    "reboot         restart",
    "factory        factory reset: delete stored settings, restart (cache and sensor calibration kept)",
    "help           this list",
};

static void cmd_set(char *args)
{
  char *key = args;
  char *value = strchr(args, ' ');
  if (value)
    *value++ = '\0';
  else
    value = (char *)"";

  cfg_key_info_t k;
  char cur[8];
  switch (config_set(key, value))
  {
  case CFG_OK:
    Serial.printf("> %s set (save to apply)\n", key);
    break;
  case CFG_ERR_RANGE:
    config_key(config_key_index(key), &k, cur, sizeof(cur));
    Serial.printf("> %s must be %g to %g, not changed\n", key, k.min, k.max);
    break;
  case CFG_ERR_KEY:
    Serial.printf("> unknown key \"%s\" (see cfg)\n", key);
    break;
  default:
    Serial.printf("> invalid value for %s\n", key);
    break;
  }
}

static void cmd_save(void)
{
  const char *key;
  char msg[96];
  if (config_check(&key, msg, sizeof(msg)) != CFG_OK)
  {
    Serial.printf("> not saved: %s %s\n", key, msg);
    return;
  }
  if (config_save() != CFG_OK)
  {
    Serial.println("> save FAILED");
    return;
  }
  Serial.printf("> saved, measurement settings applied%s\n",
                config_pending() ? "; network / BSEC settings apply after reboot" : "");
}

static void cmd_cal(const char *args)
{
  long ppm = config_app()->co2_ref_ppm;
  if (args && *args)
  {
    char *end = nullptr;
    ppm = strtol(args, &end, 10);
    if (*end || ppm < APP_MIN_CO2_REF_PPM || ppm > APP_MAX_CO2_REF_PPM)
    {
      Serial.printf("> PPM must be %d to %d\n", APP_MIN_CO2_REF_PPM, APP_MAX_CO2_REF_PPM);
      return;
    }
  }
  switch (co2_request_calibration((uint16_t)ppm))
  {
  case SENS_OK:
    Serial.printf("> CO2 calibration to %ld ppm queued\n", ppm);
    break;
  case SENS_ERR_NOT_READY:
    Serial.printf("> not yet: the SCD41 must measure for %d s first\n", APP_CO2_FRC_MIN_RUN_S);
    break;
  default:
    Serial.println("> SCD41 not detected");
    break;
  }
}

static void execute(char *line)
{
  char *args = strchr(line, ' ');
  if (args)
  {
    *args++ = '\0';
    while (*args == ' ')
      args++;
  }

  if (!strcmp(line, "m"))
  {
    Serial.println("> manual measurement queued");
    app_request_measure();
  }
  else if (!strcmp(line, "cal"))
    cmd_cal(args);
  else if (!strcmp(line, "clean"))
  {
    pm_request_clean();
    Serial.println("> fan cleaning requested (now if the SPS30 is measuring, else at its next start)");
  }
  else if (!strcmp(line, "bsec"))
  {
    if (args && !strcmp(args, "reset"))
    {
      bsec_request_reset();
      Serial.println("> BSEC state will be deleted");
    }
    else
      sensors_print_status();
  }
  else if (!strcmp(line, "pwr"))
  {
    sensors_request_power_cycle();
    Serial.println("> sensor power cycle requested");
  }
  else if (!strcmp(line, "s"))
    app_print_status();
  else if (!strcmp(line, "cfg"))
    config_print();
  else if (!strcmp(line, "set") && args && *args)
    cmd_set(args);
  else if (!strcmp(line, "save"))
    cmd_save();
  else if (!strcmp(line, "defaults"))
  {
    config_load_defaults();
    Serial.println("> defaults loaded (save to apply)");
  }
  else if (!strcmp(line, "flush"))
  {
    uplink_flush();
    Serial.println("> cache flush requested");
  }
  else if (!strcmp(line, "clear"))
  {
    uplink_cache_clear();
    Serial.println("> cache clear requested");
  }
  else if (!strcmp(line, "factory"))
  {
    Serial.println("> factory reset");
    app_request_factory_reset();
  }
  else if (!strcmp(line, "reboot"))
  {
    Serial.println("> rebooting");
    Serial.flush();
    ESP.restart();
  }
  else if (!strcmp(line, "help") || !strcmp(line, "?"))
    console_help();
  else
    Serial.printf("> unknown command \"%s\" (help)\n", line);
}

void console_help(void)
{
  Serial.println("commands (type, then Enter):");
  for (size_t i = 0; i < sizeof(HELP) / sizeof(HELP[0]); i++)
    Serial.printf("  %s\n", HELP[i]);
}

void console_run(void)
{
  while (Serial.available() > 0)
  {
    char c = (char)Serial.read();
    if (c == '\r' || c == '\n')
    {
      if (s_len == 0)
        continue;
      Serial.println();
      s_line[s_len] = '\0';
      s_len = 0;
      execute(s_line);
    }
    else if (c == '\b' || c == 0x7F)
    {
      if (s_len)
      {
        s_len--;
        Serial.print("\b \b");
      }
    }
    else if (c >= ' ' && s_len + 1 < sizeof(s_line))
    {
      s_line[s_len++] = c;
      Serial.write(c); // echo
    }
  }
}
