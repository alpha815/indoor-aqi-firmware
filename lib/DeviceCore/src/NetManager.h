#pragma once
// Wi-Fi station with reconnect, a setup hotspot, network scan and a live "join" of a new network.
//
// - Connects as a station; the core's auto-reconnect plus an explicit reconnect every retryMs
//   while down. While the hotspot is up only the explicit attempts run (every retryMs, or
//   apClientRetryMs while a device is connected to the hotspot): each attempt scans all
//   channels, which the hotspot has to share.
// - Setup hotspot (soft AP, AP+STA): opens when there are no credentials, when the station has
//   been down for apFallbackMs, or when forced on. It closes once the station has been
//   connected for apCloseDelayMs (so a setup page can still show the result), unless forced.
//   setAp() changes its password / fallback time while running: an open hotspot restarts with
//   the new password shortly after (so a reply sent through it still gets out).
// - Scan: asynchronous. While the station is down its connect attempts block scanning, so they
//   are paused until the scan ends.
// - Join: tries new credentials while running. On success they replace the current ones; on
//   failure (wrong password, network not found, timeout) the previous network is rejoined.
// - mDNS: answers as <hostname>.local and advertises _http._tcp when httpPort is set.
// - Call run() regularly from one task; all other calls from that same task.

#include <Arduino.h>
#include <WiFi.h>

class NetManager
{
public:
  static constexpr size_t kSsidMax = 32;
  static constexpr size_t kPassMax = 64;

  struct Config
  {
    const char *ssid; // empty: hotspot only (copied)
    const char *pass; // copied
    const char *hostname;
    const char *apSsid;
    const char *apPass; // >= 8 chars, or empty for an open AP (copied)
    uint32_t apFallbackMs;
    uint32_t apCloseDelayMs;
    uint32_t retryMs;         // reconnect attempt interval while down
    uint32_t apClientRetryMs; // ...while the hotspot has a device connected
    uint16_t httpPort; // 0: don't advertise a web server
  };

  enum class Scan : uint8_t
  {
    Idle,
    Starting, // waiting for the radio to accept the scan
    Running,
    Done, // results readable until scanClear() or the next scan
    Failed,
  };

  enum class Join : uint8_t
  {
    Idle,
    Trying,
    Ok,
    Failed,
  };

  enum class JoinError : uint8_t
  {
    None,
    NotFound, // no network with that name in range
    Auth,     // wrong password (or the access point refused the handshake)
    Security, // found, but its security type doesn't match or isn't supported
    Timeout,
  };

  struct Network
  {
    char ssid[kSsidMax + 1];
    int8_t rssi;
    uint8_t channel;
    wifi_auth_mode_t auth;
  };

  void begin(const Config &cfg);
  void run();

  bool connected() const { return WiFi.isConnected(); }
  const char *ssid() const { return _ssid; } // current credentials (empty: none)
  bool apActive() const { return _apActive; }
  bool apForced() const { return _apForced; }
  void setApForced(bool on);
  bool setAp(const char *pass, uint32_t fallbackMs); // pass copied; true: the open hotspot restarts
  uint32_t apCloseInMs() const; // hotspot closes in this long (0: not scheduled)
  bool mdnsActive() const { return _mdns; }
  int8_t rssi() const { return connected() ? (int8_t)WiFi.RSSI() : 0; }
  IPAddress ip() const { return WiFi.localIP(); }
  IPAddress apIp() const { return WiFi.softAPIP(); }
  uint32_t connects() const { return _connects; }     // successful station connections
  uint32_t downSinceMs() const { return _downSinceMs; } // millis() when the link went down (valid while down)

  bool startScan(); // false: a scan or join is already running
  Scan scanState() const { return _scan; }
  int16_t scanCount() const { return _scan == Scan::Done ? _scanCount : 0; }
  bool scanResult(int16_t i, Network &out) const;
  void scanClear(); // frees the results; state back to Idle (Failed stays readable until the next scan)

  bool join(const char *ssid, const char *pass, uint32_t timeoutMs); // false: busy or invalid
  Join joinState() const { return _join; }
  JoinError joinError() const { return _joinErr; }
  const char *joinSsid() const { return _joinSsid; }
  uint8_t joinReason() const { return _joinReason; } // last WIFI_REASON_* seen during the attempt
  uint32_t joinElapsedMs() const;

  static const char *joinErrorName(JoinError e);

private:
  void startAp();
  void stopAp();
  void connectSaved();
  void runScan(uint32_t now);
  void runJoin(uint32_t now, bool up);
  void endJoin(JoinError err);
  void onDisconnect(uint8_t reason);

  Config _cfg = {};
  char _ssid[kSsidMax + 1] = {};
  char _pass[kPassMax + 1] = {};
  char _apPass[kPassMax + 1] = {};
  bool _apActive = false;
  bool _apRestart = false; // hotspot restart pending (new password)
  uint32_t _apRestartAtMs = 0;
  bool _apForced = false;
  bool _mdns = false;
  bool _wasConnected = false;
  uint32_t _downSinceMs = 0;
  uint32_t _upSinceMs = 0;
  uint32_t _lastRetryMs = 0;
  uint32_t _connects = 0;

  Scan _scan = Scan::Idle;
  int16_t _scanCount = 0;
  uint32_t _scanStartMs = 0;
  bool _staPaused = false; // station connect attempts paused for a scan

  Join _join = Join::Idle;
  JoinError _joinErr = JoinError::None;
  char _joinSsid[kSsidMax + 1] = {};
  char _joinPass[kPassMax + 1] = {};
  uint32_t _joinStartMs = 0;
  uint32_t _joinTimeoutMs = 0;
  uint32_t _joinEndMs = 0;
  bool _joinBegun = false;
  // Written by the Wi-Fi event task, read by run().
  volatile uint8_t _joinReason = 0;
  volatile uint8_t _authFails = 0;
  volatile uint8_t _notFound = 0;
  volatile uint8_t _secFails = 0;
};
