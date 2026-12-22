#pragma once
// Minimal JSON writer into a caller-owned buffer. No allocation, no Arduino dependency.
//
//   JsonWriter j(buf, sizeof(buf));
//   j.beginObject().str("fw", "0.1.0").num("t", 18.4f, 2).beginArray("keys").str(nullptr, "a").endArray()
//    .endObject();
//   if (j.ok()) send(buf, j.length());
//
// Pass a key inside objects, nullptr inside arrays. NaN/inf numbers and null strings are written
// as null. Strings are escaped; UTF-8 passes through unchanged. Any overflow or nesting error
// makes ok() false for good (the buffer then holds a truncated, still NUL-terminated document).

#include <stddef.h>
#include <stdint.h>

class JsonWriter
{
public:
  static constexpr uint8_t kMaxDepth = 16;

  JsonWriter(char *buf, size_t cap);

  JsonWriter &beginObject(const char *key = nullptr);
  JsonWriter &endObject();
  JsonWriter &beginArray(const char *key = nullptr);
  JsonWriter &endArray();

  JsonWriter &str(const char *key, const char *value);
  JsonWriter &num(const char *key, double value, uint8_t decimals);
  JsonWriter &integer(const char *key, int64_t value);
  JsonWriter &boolean(const char *key, bool value);
  JsonWriter &null(const char *key);
  // Already-encoded JSON value (e.g. a nested document built elsewhere), written as-is.
  JsonWriter &raw(const char *key, const char *json);

  bool ok() const { return _ok && _depth == 0; } // complete and not truncated
  size_t length() const { return _len; }
  size_t remaining() const { return _cap - _len; }
  const char *c_str() const { return _buf; }

private:
  bool prefix(const char *key); // comma + key, checks the context
  void put(char c);
  void puts(const char *s);
  void putEscaped(const char *s);
  void open(char c, bool isArray, const char *key);
  void close(char c, bool isArray);

  char *_buf;
  size_t _cap;
  size_t _len = 0;
  bool _ok;
  uint8_t _depth = 0;
  uint16_t _isArray = 0; // bit per depth
  uint16_t _hasItem = 0; // bit per depth
};
