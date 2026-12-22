#ifdef ARDUINO // host unit tests only use LineProtocol

#include "InfluxLite.h"

namespace
{
  // Percent-encodes a query parameter value.
  void urlEncode(const char *in, char *out, size_t cap)
  {
    static const char HEX_DIGITS[] = "0123456789ABCDEF";
    size_t n = 0;
    for (; *in && n + 4 < cap; in++)
    {
      unsigned char c = (unsigned char)*in;
      if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
      {
        out[n++] = (char)c;
      }
      else
      {
        out[n++] = '%';
        out[n++] = HEX_DIGITS[c >> 4];
        out[n++] = HEX_DIGITS[c & 0x0F];
      }
    }
    out[n] = '\0';
  }

  bool startsWithNoCase(const char *s, const char *prefix)
  {
    return strncasecmp(s, prefix, strlen(prefix)) == 0;
  }
}

bool InfluxLite::begin(const Config &cfg)
{
  _client.stop();
  _configured = false;
  _status = kErrNotConfigured;
  _timeoutMs = cfg.timeoutMs;

  if (!cfg.url || !parseUrl(cfg.url))
  {
    snprintf(_msg, sizeof(_msg), "invalid url");
    return false;
  }

  char org[96], bucket[96];
  urlEncode(cfg.org ? cfg.org : "", org, sizeof(org));
  urlEncode(cfg.bucket ? cfg.bucket : "", bucket, sizeof(bucket));
  snprintf(_path, sizeof(_path), "/api/v2/write?org=%s&bucket=%s&precision=s", org, bucket);
  snprintf(_auth, sizeof(_auth), "Token %s", cfg.token ? cfg.token : "");
  _msg[0] = '\0';
  _configured = true;
  return true;
}

bool InfluxLite::parseUrl(const char *url)
{
  if (!startsWithNoCase(url, "http://"))
    return false;
  const char *p = url + 7;
  size_t n = 0;
  while (*p && *p != ':' && *p != '/' && n + 1 < sizeof(_host))
    _host[n++] = *p++;
  _host[n] = '\0';
  if (n == 0)
    return false;

  _port = 80;
  if (*p == ':')
  {
    long port = strtol(p + 1, nullptr, 10);
    if (port <= 0 || port > 65535)
      return false;
    _port = (uint16_t)port;
  }
  return true;
}

bool InfluxLite::readLine(char *buf, size_t cap, uint32_t deadline)
{
  size_t n = 0;
  while ((int32_t)(deadline - millis()) > 0)
  {
    int c = _client.read();
    if (c < 0)
    {
      if (!_client.connected() && !_client.available())
        break;
      delay(1);
      continue;
    }
    if (c == '\n')
    {
      if (n > 0 && buf[n - 1] == '\r')
        n--;
      buf[n] = '\0';
      return true;
    }
    if (n + 1 < cap)
      buf[n++] = (char)c;
  }
  buf[n] = '\0';
  return false;
}

// One request/response exchange. Returns the HTTP status or kErr*. `sentNothing` is set when
// the failure happened before any response byte arrived (a stale keep-alive connection).
int InfluxLite::attempt(const char *body, size_t len, bool &sentNothing)
{
  sentNothing = false;
  if (!_client.connected())
  {
    _client.stop();
    if (!_client.connect(_host, _port, (int32_t)_timeoutMs))
    {
      snprintf(_msg, sizeof(_msg), "connect %s:%u failed", _host, _port);
      return kErrConnect;
    }
  }

  char head[512];
  int hl = snprintf(head, sizeof(head),
                    "POST %s HTTP/1.1\r\n"
                    "Host: %s:%u\r\n"
                    "Authorization: %s\r\n"
                    "Content-Type: text/plain; charset=utf-8\r\n"
                    "Content-Length: %u\r\n"
                    "Connection: keep-alive\r\n\r\n",
                    _path, _host, _port, _auth, (unsigned)len);
  if (hl <= 0 || hl >= (int)sizeof(head) || _client.write((const uint8_t *)head, hl) != (size_t)hl ||
      _client.write((const uint8_t *)body, len) != len)
  {
    _client.stop();
    snprintf(_msg, sizeof(_msg), "send failed");
    sentNothing = true;
    return kErrSend;
  }

  const uint32_t deadline = millis() + _timeoutMs;
  char line[160];
  if (!readLine(line, sizeof(line), deadline) || strncmp(line, "HTTP/1.", 7) != 0)
  {
    _client.stop();
    snprintf(_msg, sizeof(_msg), "no response");
    sentNothing = line[0] == '\0';
    return kErrResponse;
  }
  int status = atoi(line + 9); // "HTTP/1.1 204 No Content"

  long contentLength = -1;
  bool close = false;
  while (readLine(line, sizeof(line), deadline) && line[0] != '\0')
  {
    if (startsWithNoCase(line, "content-length:"))
      contentLength = atol(line + 15);
    else if (startsWithNoCase(line, "connection:") && strcasestr(line + 11, "close"))
      close = true;
    else if (startsWithNoCase(line, "transfer-encoding:"))
      close = true; // chunked body: not worth parsing, drop the connection after it
  }

  // Body: keep the start of it as the error message, discard the rest.
  size_t kept = 0;
  long remaining = contentLength;
  while (remaining != 0 && (int32_t)(deadline - millis()) > 0)
  {
    int c = _client.read();
    if (c < 0)
    {
      if (!_client.connected())
        break;
      if (contentLength < 0 && !_client.available())
        break; // unknown length and nothing more pending
      delay(1);
      continue;
    }
    if (kept + 1 < sizeof(_msg) && c != '\n' && c != '\r')
      _msg[kept++] = (char)c;
    if (remaining > 0)
      remaining--;
  }
  _msg[kept] = '\0';

  if (close || contentLength < 0 || remaining != 0)
    _client.stop();
  return status;
}

InfluxLite::Result InfluxLite::write(const char *body, size_t len)
{
  const uint32_t start = millis();
  _msg[0] = '\0';
  if (!_configured)
  {
    _status = kErrNotConfigured;
    snprintf(_msg, sizeof(_msg), "not configured");
    return Result::ConfigError;
  }

  const bool reused = _client.connected();
  bool sentNothing = false;
  _status = attempt(body, len, sentNothing);
  if (reused && sentNothing)
    _status = attempt(body, len, sentNothing); // server had closed the idle connection

  _durationMs = millis() - start;
  return classify(_status);
}

InfluxLite::Result InfluxLite::classify(int status)
{
  if (status >= 200 && status < 300)
    return Result::Ok;
  if (status == 401 || status == 403 || status == 404)
    return Result::ConfigError;
  if (status == 400 || status == 413 || status == 422)
    return Result::BadData;
  if (status == kErrNotConfigured)
    return Result::ConfigError;
  return Result::Retry;
}

const char *InfluxLite::resultName(Result r)
{
  switch (r)
  {
  case Result::Ok:
    return "ok";
  case Result::Retry:
    return "retry";
  case Result::ConfigError:
    return "config-error";
  case Result::BadData:
    return "bad-data";
  }
  return "?";
}

#endif // ARDUINO
