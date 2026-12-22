#pragma once
// Last N log lines in RAM, each with a sequence number, for the web log view.
//
// - Storage is caller-owned (lines x lineLen bytes), so a static instance works before any
//   allocation is possible. Longer lines are truncated.
// - add() and get() are safe from any task (short critical section on the ESP32).
// - Sequence numbers start at 1 and never repeat; the oldest lines are overwritten.

#include <stddef.h>
#include <stdint.h>

#ifdef ARDUINO
#include <freertos/FreeRTOS.h>
#endif

class LogRing
{
public:
  LogRing(char *storage, uint16_t lines, uint16_t lineLen);

  void add(const char *line, size_t len); // without the trailing newline
  // Copies line `seq` into out (NUL-terminated). False if it was overwritten or not written yet.
  bool get(uint32_t seq, char *out, size_t cap) const;

  uint32_t first() const; // oldest available, == next() when empty
  uint32_t next() const;  // sequence number the next add() gets

private:
  void lock() const;
  void unlock() const;

  char *_buf;
  uint16_t _lines;
  uint16_t _lineLen;
  uint32_t _next = 1;
#ifdef ARDUINO
  mutable portMUX_TYPE _mux = portMUX_INITIALIZER_UNLOCKED;
#endif
};
