#pragma once
// Wi-Fi (station, setup hotspot, scan, live join of a new network) and wall-clock time.
//
// Scan, join and hotspot requests may come from another task holding the app lock; they are
// carried out by net_run() in the loop task. A successful join saves the new credentials.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "AppDefault.h"

typedef struct
{
  bool up;
  const char *ssid; // current credentials ("" when none)
  char ip[16];
  int8_t rssi;
  uint8_t channel;
  uint32_t connects;
  uint32_t down_ms; // while down
  bool ap;
  bool ap_forced;
  uint32_t ap_close_ms; // hotspot closes in this long (0: not scheduled)
  char ap_ip[16];
  uint8_t ap_clients;
  bool time_valid;
  uint32_t epoch;
  uint32_t syncs;
  const char *time_source; // "" (not set), "ntp" or "manual"
  uint32_t last_sync;      // epoch of the last setting, 0 = never
} net_status_t;

typedef enum
{
  NET_SCAN_IDLE = 0,
  NET_SCAN_RUNNING,
  NET_SCAN_DONE,
  NET_SCAN_FAILED,
} net_scan_state_t;

typedef struct
{
  char ssid[33];
  int8_t rssi;
  uint8_t channel;
  uint8_t auth; // wifi_auth_mode_t
} net_ap_t;

typedef enum
{
  NET_JOIN_IDLE = 0,
  NET_JOIN_TRYING,
  NET_JOIN_OK,
  NET_JOIN_FAILED,
} net_join_state_t;

typedef struct
{
  net_join_state_t state;
  const char *ssid;
  const char *error; // "" / not_found / auth / security / timeout / busy
  uint8_t reason;    // last WIFI_REASON_* seen (0: none)
  uint32_t elapsed_ms;
} net_join_t;

typedef enum
{
  NET_OK = 0,
  NET_ERR_BUSY,  // a scan or join is already running
  NET_ERR_VALUE, // SSID empty / too long, password too short / too long; time out of range
} net_err_t;

void net_init(const net_cfg_t *cfg, const char *dev_id); // cfg must stay valid (static)
void net_run(void);
void net_apply_ap(const net_cfg_t *cfg); // new hotspot password / fallback time (an open hotspot restarts)
void net_status(net_status_t *out);
void net_print_status(void);
const char *net_hostname(void); // mDNS name (.local) and DHCP hostname: iaq-<last 6 hex digits of the MAC>
const char *net_ap_ssid(void);  // setup hotspot name: AQI-<loc>-<last 6 hex digits of the MAC, upper case>

bool net_is_up(void); // station connected (safe from any task)
int8_t net_rssi(void);

net_err_t net_scan_request(void);
net_scan_state_t net_scan_state(uint32_t *age_ms); // age of the last finished scan
size_t net_scan_count(void);
const net_ap_t *net_scan_get(size_t i); // strongest first, one entry per name
const char *net_auth_name(uint8_t auth);
bool net_auth_supported(uint8_t auth); // the station can join this security type

// Tries the network now; saved when it works, else the device goes back to the current one.
net_err_t net_join_request(const char *ssid, const char *pass);
void net_join_status(net_join_t *out);
void net_ap_request(bool on); // keep the setup hotspot on (until off or restart) / back to automatic

// Clock from a browser. force: always set it; otherwise only when it is not set or off by more
// than APP_CLOCK_DRIFT_MAX_S (else the NTP-kept clock stays). offset_ms: device minus given (0
// when it was not set). The next SNTP sync replaces a time set here.
net_err_t net_time_set(uint64_t epoch_ms, bool force, int32_t *offset_ms, bool *applied);
bool net_time_valid(void);
uint32_t net_epoch(void);       // 0 if not valid
uint64_t net_epoch_ms(void);    // 0 if not valid
uint32_t net_ms_to_epoch(uint32_t millis_value);
uint32_t net_sync_count(void);  // increments on every SNTP sync or manual setting
