#pragma once
// Builds one InfluxDB line-protocol line into a caller-supplied buffer (no heap).
//
//   LineProtocol lp(buf, sizeof(buf));
//   lp.measurement("air").tag("dev", id).field("t", 18.42f, 2).fieldInt("pm25", 31).timestamp(ts);
//   size_t n = lp.end(); // 0 = overflow or no fields
//
// Escaping follows the line-protocol rules. NaN/Inf float fields are skipped (not representable).

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

class LineProtocol
{
public:
  LineProtocol(char *buf, size_t cap);

  LineProtocol &measurement(const char *name);
  LineProtocol &tag(const char *key, const char *value); // empty value: tag skipped
  LineProtocol &field(const char *key, float value, uint8_t decimals);
  LineProtocol &fieldInt(const char *key, int64_t value);
  LineProtocol &fieldBool(const char *key, bool value);
  LineProtocol &fieldStr(const char *key, const char *value);
  LineProtocol &timestamp(uint32_t epochS);

  // Terminates the line with '\n' (and a NUL after it). Returns the length including '\n',
  // or 0 if the buffer overflowed, the call order was wrong or no field was written.
  size_t end();

  bool ok() const { return _ok; }

private:
  enum Stage : uint8_t
  {
    Start,
    Tags,
    Fields,
    Done
  };

  void put(char c);
  void putRaw(const char *s);
  void putEscaped(const char *s, const char *specials);
  bool beginField(const char *key);

  char *_buf;
  size_t _cap;
  size_t _len = 0;
  bool _ok = true;
  Stage _stage = Start;
  uint16_t _fields = 0;
};
