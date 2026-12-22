#include "LogRing.h"

#include <string.h>

LogRing::LogRing(char *storage, uint16_t lines, uint16_t lineLen) : _buf(storage), _lines(lines), _lineLen(lineLen)
{
}

void LogRing::lock() const
{
#ifdef ARDUINO
  portENTER_CRITICAL(&_mux);
#endif
}

void LogRing::unlock() const
{
#ifdef ARDUINO
  portEXIT_CRITICAL(&_mux);
#endif
}

void LogRing::add(const char *line, size_t len)
{
  if (!_buf || _lines == 0 || _lineLen < 2)
    return;
  if (len > (size_t)_lineLen - 1)
    len = _lineLen - 1;
  lock();
  char *slot = _buf + (size_t)(_next % _lines) * _lineLen;
  memcpy(slot, line, len);
  slot[len] = '\0';
  _next++;
  unlock();
}

bool LogRing::get(uint32_t seq, char *out, size_t cap) const
{
  if (!_buf || cap == 0)
    return false;
  bool ok = false;
  lock();
  if (seq < _next && seq + _lines >= _next && seq != 0)
  {
    const char *slot = _buf + (size_t)(seq % _lines) * _lineLen;
    size_t n = strnlen(slot, _lineLen);
    if (n > cap - 1)
      n = cap - 1;
    memcpy(out, slot, n);
    out[n] = '\0';
    ok = true;
  }
  unlock();
  return ok;
}

uint32_t LogRing::first() const
{
  lock();
  uint32_t n = _next;
  unlock();
  return n > _lines ? n - _lines : 1;
}

uint32_t LogRing::next() const
{
  lock();
  uint32_t n = _next;
  unlock();
  return n;
}
