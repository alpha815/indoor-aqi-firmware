#include <Arduino.h>
#include <stdarg.h>

#include "AppDefault.h"
#include "AppLog.h"

static char s_lines[APP_LOG_LINES][APP_LOG_LINE_LEN];
static LogRing s_ring(&s_lines[0][0], APP_LOG_LINES, APP_LOG_LINE_LEN);

void app_log(char lvl, const char *tag, const char *fmt, ...)
{
  char buf[256];
  int n = snprintf(buf, sizeof(buf), "[%9.3f] %c %-6s ", millis() / 1000.0f, lvl, tag);
  if (n < 0)
    return;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf + n, sizeof(buf) - n, fmt, ap);
  va_end(ap);

  s_ring.add(buf, strlen(buf));
  Serial.println(buf);
}

LogRing *log_ring(void)
{
  return &s_ring;
}
