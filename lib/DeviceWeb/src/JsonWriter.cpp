#include "JsonWriter.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

JsonWriter::JsonWriter(char *buf, size_t cap) : _buf(buf), _cap(cap), _ok(buf && cap > 0)
{
  if (_ok)
    _buf[0] = '\0';
}

void JsonWriter::put(char c)
{
  if (!_ok)
    return;
  if (_len + 1 >= _cap)
  {
    _ok = false;
    return;
  }
  _buf[_len++] = c;
  _buf[_len] = '\0';
}

void JsonWriter::puts(const char *s)
{
  while (_ok && *s)
    put(*s++);
}

void JsonWriter::putEscaped(const char *s)
{
  static const char HEX_DIGITS[] = "0123456789abcdef";
  put('"');
  for (; _ok && *s; s++)
  {
    unsigned char c = (unsigned char)*s;
    switch (c)
    {
    case '"':
      puts("\\\"");
      break;
    case '\\':
      puts("\\\\");
      break;
    case '\n':
      puts("\\n");
      break;
    case '\r':
      puts("\\r");
      break;
    case '\t':
      puts("\\t");
      break;
    default:
      if (c < 0x20)
      {
        puts("\\u00");
        put(HEX_DIGITS[c >> 4]);
        put(HEX_DIGITS[c & 0x0F]);
      }
      else
      {
        put((char)c);
      }
    }
  }
  put('"');
}

bool JsonWriter::prefix(const char *key)
{
  if (!_ok)
    return false;
  if (_depth == 0)
  {
    // only one top-level value, without a key
    if (_len != 0 || key)
      _ok = false;
    return _ok;
  }
  const uint16_t bit = 1u << (_depth - 1);
  const bool inArray = _isArray & bit;
  if (inArray == (key != nullptr))
  {
    _ok = false; // key in an array, or missing key in an object
    return false;
  }
  if (_hasItem & bit)
    put(',');
  _hasItem |= bit;
  if (key)
  {
    putEscaped(key);
    put(':');
  }
  return _ok;
}

void JsonWriter::open(char c, bool isArray, const char *key)
{
  if (!prefix(key))
    return;
  if (_depth >= kMaxDepth)
  {
    _ok = false;
    return;
  }
  put(c);
  const uint16_t bit = 1u << _depth;
  _depth++;
  if (isArray)
    _isArray |= bit;
  else
    _isArray &= ~bit;
  _hasItem &= ~bit;
}

void JsonWriter::close(char c, bool isArray)
{
  if (!_ok)
    return;
  if (_depth == 0 || ((_isArray >> (_depth - 1)) & 1u) != (isArray ? 1u : 0u))
  {
    _ok = false;
    return;
  }
  _depth--;
  put(c);
}

JsonWriter &JsonWriter::beginObject(const char *key)
{
  open('{', false, key);
  return *this;
}

JsonWriter &JsonWriter::endObject()
{
  close('}', false);
  return *this;
}

JsonWriter &JsonWriter::beginArray(const char *key)
{
  open('[', true, key);
  return *this;
}

JsonWriter &JsonWriter::endArray()
{
  close(']', true);
  return *this;
}

JsonWriter &JsonWriter::str(const char *key, const char *value)
{
  if (prefix(key))
  {
    if (value)
      putEscaped(value);
    else
      puts("null");
  }
  return *this;
}

JsonWriter &JsonWriter::num(const char *key, double value, uint8_t decimals)
{
  if (!prefix(key))
    return *this;
  if (!isfinite(value))
  {
    puts("null");
    return *this;
  }
  char tmp[32];
  int n = snprintf(tmp, sizeof(tmp), "%.*f", decimals > 9 ? 9 : decimals, value);
  if (n <= 0 || (size_t)n >= sizeof(tmp))
  {
    _ok = false;
    return *this;
  }
  if (strcmp(tmp, "-0") == 0 || (tmp[0] == '-' && strspn(tmp + 1, "0.") == strlen(tmp + 1)))
    puts(tmp + 1); // no negative zero
  else
    puts(tmp);
  return *this;
}

JsonWriter &JsonWriter::integer(const char *key, int64_t value)
{
  if (prefix(key))
  {
    char tmp[24];
    snprintf(tmp, sizeof(tmp), "%lld", (long long)value);
    puts(tmp);
  }
  return *this;
}

JsonWriter &JsonWriter::boolean(const char *key, bool value)
{
  if (prefix(key))
    puts(value ? "true" : "false");
  return *this;
}

JsonWriter &JsonWriter::null(const char *key)
{
  if (prefix(key))
    puts("null");
  return *this;
}

JsonWriter &JsonWriter::raw(const char *key, const char *json)
{
  if (prefix(key))
    puts(json && json[0] ? json : "null");
  return *this;
}
