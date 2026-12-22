#pragma once
// Timestamped logging: [uptime s] level tag message
// Goes to Serial and to a RAM ring of the last APP_LOG_LINES lines (web log view).
// Safe from any task.

#include <stdint.h>
#include "LogRing.h"

void app_log(char lvl, const char *tag, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
LogRing *log_ring(void);

#define LOGD(tag, fmt, ...) app_log('D', tag, fmt, ##__VA_ARGS__)
#define LOGI(tag, fmt, ...) app_log('I', tag, fmt, ##__VA_ARGS__)
#define LOGW(tag, fmt, ...) app_log('W', tag, fmt, ##__VA_ARGS__)
#define LOGE(tag, fmt, ...) app_log('E', tag, fmt, ##__VA_ARGS__)
