#pragma once
// Delivers records to InfluxDB from its own FreeRTOS task.
//
// - submit() queues a record (non-blocking, any task).
// - The task writes it immediately when the link is up and no backoff is active; otherwise, or
//   when the write fails retryably, the record goes to the PointCache.
// - When the link is healthy the task drains the cache in batches (oldest first). Influx accepts
//   out-of-order points, so fresh data is never held behind the backlog.
// - 400/413/422 (bad data): the batch is dropped so one bad record can't block the queue.
//   401/403/404 (config): records are kept, retried every configRetryMs.
// - Records are opaque: toLine() turns one into '\n'-terminated line protocol (0 = drop it).
// - The cache and the writer are owned by the task; use the request*() calls to act on them.

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include "InfluxLite.h"
#include "PointCache.h"

class Uplink
{
public:
  using ToLineFn = size_t (*)(const uint8_t *rec, size_t len, char *out, size_t cap);
  using LinkUpFn = bool (*)();

  struct Config
  {
    uint8_t queueLen;
    uint32_t taskStack;
    uint8_t taskPrio;
    int8_t taskCore;
    uint16_t batchRecords;
    uint32_t batchBytes;
    uint32_t backoffMinMs;
    uint32_t backoffMaxMs;
    uint32_t configRetryMs;
  };

  struct Stats
  {
    uint32_t sentLive;    // records written straight away
    uint32_t sentCached;  // records written from the cache
    uint32_t cachedTotal; // records that went to the cache
    uint32_t dropped;     // bad data, encode failure, cache write failure, queue full
    uint32_t writeErrors; // failed write attempts
    int lastStatus;       // HTTP status or InfluxLite::kErr*
    InfluxLite::Result lastResult;
    char lastMessage[96];
    uint32_t lastWriteMs;   // millis() of the last write attempt, 0 = none
    uint32_t lastOkMs;      // millis() of the last successful write, 0 = none
    uint32_t lastDurationMs;
    uint32_t retryInMs;     // remaining backoff, 0 = none
    PointCache::Stats cache;
  };

  static constexpr size_t kMaxRecord = PointCache::kMaxRecord;
  static constexpr size_t kMaxLine = 512; // toLine() never needs more than this per record

  bool begin(InfluxLite &db, PointCache &cache, ToLineFn toLine, LinkUpFn linkUp, const Config &cfg);

  bool submit(const uint8_t *rec, size_t len); // false: queue full or too long (record lost)
  void requestFlush();                         // drain the cache now, ignoring backoff
  void requestClear();                         // delete everything in the cache
  Stats stats();                               // consistent snapshot

private:
  struct Item
  {
    uint8_t len;
    uint8_t data[kMaxRecord];
  };

  static void taskEntry(void *self);
  void task();
  void handle(const Item &item);
  void drain();
  bool backoffActive(uint32_t now) const;
  void noteResult(InfluxLite::Result r, uint32_t now);
  void publishStats();

  InfluxLite *_db = nullptr;
  PointCache *_cache = nullptr;
  ToLineFn _toLine = nullptr;
  LinkUpFn _linkUp = nullptr;
  Config _cfg = {};
  QueueHandle_t _queue = nullptr;
  portMUX_TYPE _mux = portMUX_INITIALIZER_UNLOCKED;

  volatile bool _flushReq = false;
  volatile uint32_t _queueDrops = 0; // submit() calls that found the queue full
  volatile bool _clearReq = false;

  // task-owned
  uint32_t _retryAtMs = 0;
  uint32_t _backoffMs = 0;
  bool _inBackoff = false;
  char *_body = nullptr;  // batch body buffer (batchBytes)
  uint8_t *_recs = nullptr; // peeked records
  uint16_t *_lens = nullptr;
  Stats _work = {};   // task's copy
  Stats _shared = {}; // published copy (under _mux)
};
