#include "Uplink.h"

bool Uplink::begin(InfluxLite &db, PointCache &cache, ToLineFn toLine, LinkUpFn linkUp, const Config &cfg)
{
  _db = &db;
  _cache = &cache;
  _toLine = toLine;
  _linkUp = linkUp;
  _cfg = cfg;

  _body = (char *)malloc(_cfg.batchBytes);
  _recs = (uint8_t *)malloc(_cfg.batchBytes);
  _lens = (uint16_t *)malloc(sizeof(uint16_t) * _cfg.batchRecords);
  _queue = xQueueCreate(_cfg.queueLen, sizeof(Item));
  if (!_body || !_recs || !_lens || !_queue)
    return false;

  _work.cache = _cache->stats();
  publishStats();
  return xTaskCreatePinnedToCore(taskEntry, "uplink", _cfg.taskStack, this, _cfg.taskPrio, nullptr,
                                 _cfg.taskCore < 0 ? tskNO_AFFINITY : _cfg.taskCore) == pdPASS;
}

bool Uplink::submit(const uint8_t *rec, size_t len)
{
  if (!_queue || len == 0 || len > kMaxRecord)
    return false;
  Item it;
  it.len = (uint8_t)len;
  memcpy(it.data, rec, len);
  if (xQueueSend(_queue, &it, 0) == pdTRUE)
    return true;
  _queueDrops = _queueDrops + 1;
  return false;
}

void Uplink::requestFlush()
{
  _flushReq = true;
}

void Uplink::requestClear()
{
  _clearReq = true;
}

Uplink::Stats Uplink::stats()
{
  portENTER_CRITICAL(&_mux);
  Stats s = _shared;
  portEXIT_CRITICAL(&_mux);
  s.dropped += _queueDrops;
  uint32_t now = millis();
  s.retryInMs = (s.retryInMs && (int32_t)(s.retryInMs - now) > 0) ? s.retryInMs - now : 0;
  return s;
}

// ---------------- task ----------------

void Uplink::taskEntry(void *self)
{
  static_cast<Uplink *>(self)->task();
}

void Uplink::task()
{
  for (;;)
  {
    Item it;
    if (xQueueReceive(_queue, &it, pdMS_TO_TICKS(250)) == pdTRUE)
    {
      handle(it);
    }
    else
    {
      if (_clearReq)
      {
        _clearReq = false;
        _cache->clear();
      }
      if (!_cache->empty() && _linkUp() && (_flushReq || !backoffActive(millis())))
      {
        _flushReq = false;
        drain();
      }
    }
    _work.cache = _cache->stats();
    publishStats();
  }
}

bool Uplink::backoffActive(uint32_t now) const
{
  return _inBackoff && (int32_t)(_retryAtMs - now) > 0;
}

void Uplink::noteResult(InfluxLite::Result r, uint32_t now)
{
  _work.lastResult = r;
  _work.lastStatus = _db->lastStatus();
  _work.lastDurationMs = _db->lastDurationMs();
  _work.lastWriteMs = now | 1;
  snprintf(_work.lastMessage, sizeof(_work.lastMessage), "%s", _db->lastMessage());

  if (r == InfluxLite::Result::Ok || r == InfluxLite::Result::BadData)
  {
    if (r == InfluxLite::Result::Ok)
      _work.lastOkMs = now | 1;
    _inBackoff = false;
    _backoffMs = 0;
    return;
  }

  _work.writeErrors++;
  if (r == InfluxLite::Result::ConfigError)
    _backoffMs = _cfg.configRetryMs;
  else
    _backoffMs = _backoffMs == 0 ? _cfg.backoffMinMs : min(_backoffMs * 2, _cfg.backoffMaxMs);
  _inBackoff = true;
  _retryAtMs = now + _backoffMs;
}

void Uplink::handle(const Item &it)
{
  const uint32_t now = millis();

  if (_linkUp() && !backoffActive(now))
  {
    size_t n = _toLine(it.data, it.len, _body, _cfg.batchBytes);
    if (n == 0)
    {
      _work.dropped++;
      return;
    }
    InfluxLite::Result r = _db->write(_body, n);
    noteResult(r, millis());
    if (r == InfluxLite::Result::Ok)
    {
      _work.sentLive++;
      return;
    }
    if (r == InfluxLite::Result::BadData)
    {
      _work.dropped++;
      return;
    }
  }

  if (_cache->push(it.data, it.len))
    _work.cachedTotal++;
  else
    _work.dropped++;
}

void Uplink::drain()
{
  size_t n = _cache->peek(_recs, _cfg.batchBytes, _lens, _cfg.batchRecords);
  if (n == 0)
    return;

  // Build the body. Stop while there is still room for a full line, so toLine() returning 0
  // always means "unencodable record" (skipped), never "doesn't fit".
  size_t used = 0, off = 0, taken = 0, skipped = 0;
  for (; taken < n && _cfg.batchBytes - used >= kMaxLine; taken++)
  {
    size_t len = _toLine(_recs + off, _lens[taken], _body + used, _cfg.batchBytes - used);
    if (len == 0)
      skipped++;
    used += len;
    off += _lens[taken];
  }
  if (taken < n)
    n = _cache->peek(_recs, _cfg.batchBytes, _lens, taken); // so ack() removes only these
  _work.dropped += skipped;
  if (used == 0)
  {
    _cache->ack(); // nothing encodable in this batch
    return;
  }
  n -= skipped;

  InfluxLite::Result r = _db->write(_body, used);
  noteResult(r, millis());
  if (r == InfluxLite::Result::Ok)
  {
    _cache->ack();
    _work.sentCached += n;
  }
  else if (r == InfluxLite::Result::BadData)
  {
    _cache->ack();
    _work.dropped += n;
  }
}

void Uplink::publishStats()
{
  _work.retryInMs = _inBackoff ? _retryAtMs : 0; // absolute; stats() converts
  portENTER_CRITICAL(&_mux);
  _shared = _work;
  portEXIT_CRITICAL(&_mux);
}
