#pragma once
// Settings: loaded from NVS at boot (defaults when absent or from an older layout).
// set/defaults work on an edited copy; config_save() checks it, stores it and:
// - measurement settings (config_app()) take effect at once; config_app_generation() changes,
//   so the loop can hand them to the measurement cycle;
// - network settings (config_net(): InfluxDB, NTP, location) take effect after a restart (the
//   uplink task reads them), except the hotspot ones (ap_pass, ap_fallback_s): those take effect
//   at once and config_net_generation() changes. Wi-Fi credentials change through
//   config_store_wifi() instead.
// Not thread-safe: call from the app loop or with the app lock held (web handlers).

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "AppDefault.h"

typedef enum
{
  CFG_OK = 0,
  CFG_ERR_NVS,       // NVS not usable: running on defaults
  CFG_ERR_CORRECTED, // stored values were out of range and were clamped (boot)
  CFG_ERR_KEY,       // unknown key
  CFG_ERR_VALUE,     // value not parseable / too long
  CFG_ERR_RANGE,     // value outside its limits, or settings that don't fit together
} cfg_err_t;

cfg_err_t config_init(void); // also increments the boot counter
const app_cfg_t *config_app(void);
const net_cfg_t *config_net(void);
const char *config_device_id(void); // 12 lowercase hex digits of the Wi-Fi MAC
uint32_t config_boot_count(void);

typedef enum
{
  CFG_TYPE_STR,
  CFG_TYPE_INT,
  CFG_TYPE_FLOAT,
} cfg_type_t;

typedef struct
{
  const char *name;
  cfg_type_t type;
  bool secret;      // value is never given out
  bool set;         // strings: non-empty (the only thing known about a secret)
  uint16_t max_len; // strings: longest accepted value
  bool live;        // takes effect when saved (else after a restart)
  double min, max;  // numbers: accepted range
} cfg_key_info_t;

cfg_err_t config_set(const char *key, const char *value); // edited copy; RANGE: outside the key's limits
// Rules between settings (edited copy). On failure: the key to blame and a message.
cfg_err_t config_check(const char **key, char *msg, size_t cap);
cfg_err_t config_save(void);           // check, store, apply the measurement part (RANGE: check failed)
void config_load_defaults(void);       // edited copy; config_save() to keep
bool config_pending(void);             // saved network settings waiting for a restart
uint32_t config_app_generation(void);  // changes whenever config_app() does
uint32_t config_net_generation(void);  // changes whenever a hotspot setting in config_net() does
void config_snapshot(void); // remember the edited copy (one level)...
void config_restore(void);  // ...and go back to it, e.g. when one of several changes is invalid
void config_print(void);                                  // edited copy; secrets are not printed

// Wi-Fi credentials the network layer has just joined with: running and edited copies, saved
// together with the running measurement settings.
cfg_err_t config_store_wifi(const char *ssid, const char *pass);
// Factory reset: deletes the stored settings (the next boot runs on the firmware defaults).
cfg_err_t config_erase(void);

// Key list of the edited copy, in a fixed order. value gets the text form ("" for secrets).
size_t config_key_count(void);
bool config_key(size_t i, cfg_key_info_t *out, char *value, size_t cap);
int config_key_index(const char *name); // -1: unknown
