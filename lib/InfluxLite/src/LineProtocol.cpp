#include "LineProtocol.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

// Characters that need a backslash, per element type.
static const char ESC_MEASUREMENT[] = ", ";
static const char ESC_KEY[] = ",= "; // tag keys, tag values, field keys
static const char ESC_STRING[] = "\"\\";

LineProtocol::LineProtocol(char *buf, size_t cap) : _buf(buf), _cap(cap)
{
  if (_cap > 0)
    _buf[0] = '\0';
  else
    _ok = false;
}

void LineProtocol::put(char c)
{
  // Always keep room for the terminating NUL.
  if (!_ok || _len + 1 >= _cap)
  {
    _ok = false;
    return;
  }
  _buf[_len++] = c;
  _buf[_len] = '\0';
}

void LineProtocol::putRaw(const char *s)
{
  while (*s)
    put(*s++);
}

void LineProtocol::putEscaped(const char *s, const char *specials)
{
  for (; *s; s++)
  {
    if (*s == '\n' || *s == '\r')
      continue; // newlines can't be escaped in line protocol: drop them
    if (strchr(specials, *s))
      put('\\');
    put(*s);
  }
}

LineProtocol &LineProtocol::measurement(const char *name)
{
  if (_stage != Start || !name || !*name)
    _ok = false;
  putEscaped(name ? name : "", ESC_MEASUREMENT);
  _stage = Tags;
  return *this;
}

LineProtocol &LineProtocol::tag(const char *key, const char *value)
{
  if (_stage != Tags)
  {
    _ok = false;
    return *this;
  }
  if (!value || !*value)
    return *this; // empty tag values are not allowed by line protocol
  put(',');
  putEscaped(key, ESC_KEY);
  put('=');
  putEscaped(value, ESC_KEY);
  return *this;
}

bool LineProtocol::beginField(const char *key)
{
  if (_stage == Tags)
  {
    put(' ');
    _stage = Fields;
  }
  else if (_stage == Fields)
  {
    put(',');
  }
  else
  {
    _ok = false;
    return false;
  }
  putEscaped(key, ESC_KEY);
  put('=');
  _fields++;
  return true;
}

LineProtocol &LineProtocol::field(const char *key, float value, uint8_t decimals)
{
  if (isnan(value) || isinf(value))
    return *this;
  if (beginField(key))
  {
    char num[32];
    snprintf(num, sizeof(num), "%.*f", decimals, (double)value);
    putRaw(num);
  }
  return *this;
}

LineProtocol &LineProtocol::fieldInt(const char *key, int64_t value)
{
  if (beginField(key))
  {
    char num[24];
    snprintf(num, sizeof(num), "%lldi", (long long)value);
    putRaw(num);
  }
  return *this;
}

LineProtocol &LineProtocol::fieldBool(const char *key, bool value)
{
  if (beginField(key))
    putRaw(value ? "true" : "false");
  return *this;
}

LineProtocol &LineProtocol::fieldStr(const char *key, const char *value)
{
  if (beginField(key))
  {
    put('"');
    putEscaped(value ? value : "", ESC_STRING);
    put('"');
  }
  return *this;
}

LineProtocol &LineProtocol::timestamp(uint32_t epochS)
{
  if (_stage != Fields)
  {
    _ok = false;
    return *this;
  }
  char num[16];
  snprintf(num, sizeof(num), " %lu", (unsigned long)epochS);
  putRaw(num);
  _stage = Done;
  return *this;
}

size_t LineProtocol::end()
{
  if (_fields == 0 || _stage == Start || _stage == Tags)
    _ok = false;
  put('\n');
  return _ok ? _len : 0;
}
