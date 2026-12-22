#pragma once
// Minimal InfluxDB 2.x writer: HTTP/1.1 POST /api/v2/write over a reused (keep-alive) TCP
// connection. Plain HTTP only (local LAN). Blocking: call it from a task that may block for up
// to timeoutMs.

#include <Arduino.h>
#include <WiFiClient.h>

class InfluxLite
{
public:
  enum class Result : uint8_t
  {
    Ok,          // 2xx
    Retry,       // network error, timeout, 429, 5xx: try again later
    ConfigError, // 401/403/404: token, org or bucket wrong: retrying won't help until fixed
    BadData,     // 400/413/422: this body will never be accepted: drop it
  };

  struct Config
  {
    const char *url; // http://host[:port]
    const char *org;
    const char *bucket;
    const char *token;
    uint32_t timeoutMs;
  };

  // Negative lastStatus() values
  static constexpr int kErrConnect = -1;
  static constexpr int kErrSend = -2;
  static constexpr int kErrResponse = -3;
  static constexpr int kErrNotConfigured = -4;

  bool begin(const Config &cfg); // false if the URL is not a valid http:// URL
  bool configured() const { return _configured; }

  // body: one or more '\n'-terminated lines.
  Result write(const char *body, size_t len);

  int lastStatus() const { return _status; }        // HTTP status or kErr*
  const char *lastMessage() const { return _msg; }  // start of the error body, or a short reason
  uint32_t lastDurationMs() const { return _durationMs; }
  static const char *resultName(Result r);

private:
  bool parseUrl(const char *url);
  int attempt(const char *body, size_t len, bool &sentNothing);
  bool readLine(char *buf, size_t cap, uint32_t deadline);
  static Result classify(int status);

  WiFiClient _client;
  bool _configured = false;
  uint32_t _timeoutMs = 4000;
  char _host[64] = {};
  uint16_t _port = 80;
  char _path[256] = {};
  char _auth[160] = {};
  int _status = kErrNotConfigured;
  char _msg[128] = {};
  uint32_t _durationMs = 0;
};
