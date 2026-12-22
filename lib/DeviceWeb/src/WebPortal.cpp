#ifdef ARDUINO

#include "WebPortal.h"

#include <LittleFS.h>
#include <Update.h>
#include <WiFi.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <esp_timer.h>

#include "JsonWriter.h"

static constexpr size_t kSysJsonCap = 1536;
static constexpr size_t kLogsJsonCap = 8192;
static constexpr size_t kLogLineCap = 256;

static const char FALLBACK_PAGE[] = R"HTML(<!DOCTYPE html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Device</title>
<style>body{font:15px system-ui,sans-serif;margin:2em;max-width:40em}code{background:#eee;padding:0 .3em}</style>
</head><body>
<h2>Device web interface</h2>
<p>No UI bundle in this firmware. API: <a href="/api/sys">/api/sys</a> · <a href="/api/status">/api/status</a>
· <a href="/api/config">/api/config</a> · <a href="/api/logs">/api/logs</a></p>
<h3>Firmware update</h3>
<form method="post" action="/api/ota" enctype="multipart/form-data">
<input type="file" name="firmware" accept=".bin"> <button>Upload</button></form>
<p>The device restarts into the new firmware after a successful upload.</p>
</body></html>
)HTML";

static const char *resetReasonName(esp_reset_reason_t r)
{
  switch (r)
  {
  case ESP_RST_POWERON:
    return "power-on";
  case ESP_RST_EXT:
    return "external";
  case ESP_RST_SW:
    return "software";
  case ESP_RST_PANIC:
    return "panic";
  case ESP_RST_INT_WDT:
    return "int-wdt";
  case ESP_RST_TASK_WDT:
    return "task-wdt";
  case ESP_RST_WDT:
    return "wdt";
  case ESP_RST_DEEPSLEEP:
    return "deep-sleep";
  case ESP_RST_BROWNOUT:
    return "brownout";
  case ESP_RST_SDIO:
    return "sdio";
  default:
    return "unknown";
  }
}

static const char *otaStateName(const esp_partition_t *p)
{
  esp_ota_img_states_t st;
  if (!p || esp_ota_get_state_partition(p, &st) != ESP_OK)
    return "factory";
  switch (st)
  {
  case ESP_OTA_IMG_NEW:
    return "new";
  case ESP_OTA_IMG_PENDING_VERIFY:
    return "pending-verify";
  case ESP_OTA_IMG_VALID:
    return "valid";
  case ESP_OTA_IMG_INVALID:
    return "invalid";
  case ESP_OTA_IMG_ABORTED:
    return "aborted";
  default:
    return "undefined";
  }
}

// ---------------- public ----------------

bool WebPortal::begin(const Config &cfg)
{
  _cfg = cfg;
  _appSize = ESP.getSketchSize();
  _logSent = _cfg.logs ? _cfg.logs->next() : 0;

  _server = new AsyncWebServer(_cfg.port);
  _events = new AsyncEventSource("/api/events");
  if (!_server || !_events)
    return false;

  DefaultHeaders::Instance().addHeader("Access-Control-Allow-Origin", "*");
  DefaultHeaders::Instance().addHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  DefaultHeaders::Instance().addHeader("Access-Control-Allow-Headers", "Content-Type");

  _server->addHandler(_events);

  _server->on("/api/sys", HTTP_GET, [this](AsyncWebServerRequest *r) { handleSys(r); });
  if (_cfg.logs)
    _server->on("/api/logs", HTTP_GET, [this](AsyncWebServerRequest *r) { handleLogs(r); });
  _server->on(
      "/api/ota", HTTP_POST, [this](AsyncWebServerRequest *r) { handleOtaDone(r); },
      [this](AsyncWebServerRequest *r, const String &, size_t index, uint8_t *data, size_t len, bool final) {
        handleOtaChunk(r, index, data, len, final);
      });
  _server->on("/api/reboot", HTTP_POST, [this](AsyncWebServerRequest *r) {
    sendOk(r);
    requestReboot();
  });
  _server->on("/", HTTP_GET, [this](AsyncWebServerRequest *r) {
    if (!sendAsset(r, "/index.html"))
      r->send(200, "text/html", FALLBACK_PAGE);
  });
  _server->onNotFound([this](AsyncWebServerRequest *r) { handleNotFound(r); });

  _server->begin();
  return true;
}

void WebPortal::run()
{
  pushLogs();

  if (_rebootReq && (int32_t)(millis() - _rebootAtMs) >= 0)
  {
    Serial.println("rebooting (web request)");
    Serial.flush();
    ESP.restart();
  }
}

void WebPortal::setAssets(const Asset *assets, size_t count)
{
  _assets = assets;
  _assetCount = count;
}

bool WebPortal::event(const char *name, const char *data, uint32_t id)
{
  if (!_events || _events->count() == 0)
    return false;
  return _events->send(data, name, id) != AsyncEventSource::DISCARDED;
}

size_t WebPortal::eventClients() const
{
  return _events ? _events->count() : 0;
}

void WebPortal::requestReboot()
{
  _rebootAtMs = millis() + _cfg.rebootDelayMs;
  _rebootReq = true;
}

void WebPortal::sendJson(AsyncWebServerRequest *req, int code, const char *json)
{
  req->send(code, "application/json", json);
}

void WebPortal::sendError(AsyncWebServerRequest *req, int code, const char *msg)
{
  char buf[160];
  JsonWriter j(buf, sizeof(buf));
  j.beginObject().boolean("ok", false).str("error", msg).endObject();
  sendJson(req, code, j.ok() ? buf : "{\"ok\":false}");
}

void WebPortal::sendOk(AsyncWebServerRequest *req)
{
  sendJson(req, 200, "{\"ok\":true}");
}

// ---------------- routes ----------------

void WebPortal::handleSys(AsyncWebServerRequest *req)
{
  char *buf = (char *)malloc(kSysJsonCap);
  if (!buf)
  {
    sendError(req, 503, "out of memory");
    return;
  }

  const esp_partition_t *running = esp_ota_get_running_partition();
  const esp_partition_t *next = esp_ota_get_next_update_partition(nullptr);
  const bool staUp = WiFi.isConnected();
  const bool apOn = (WiFi.getMode() & WIFI_MODE_AP) != 0;

  JsonWriter j(buf, kSysJsonCap);
  j.beginObject();
  j.str("fw", _cfg.fwVersion).str("sdk", ESP.getSdkVersion());
  j.integer("uptime_s", esp_timer_get_time() / 1000000).str("reset", resetReasonName(esp_reset_reason()));

  j.beginObject("chip")
      .str("model", ESP.getChipModel())
      .integer("rev", ESP.getChipRevision())
      .integer("cores", ESP.getChipCores())
      .integer("mhz", ESP.getCpuFreqMHz())
      .endObject();

  j.beginObject("heap")
      .integer("size", ESP.getHeapSize())
      .integer("free", ESP.getFreeHeap())
      .integer("min", ESP.getMinFreeHeap())
      .integer("max_block", ESP.getMaxAllocHeap())
      .endObject();

  j.beginObject("flash")
      .integer("size", ESP.getFlashChipSize())
      .integer("app_used", _appSize)
      .integer("app_slot", running ? running->size : 0)
      .str("running", running ? running->label : "")
      .str("next", next ? next->label : "")
      .str("state", otaStateName(running))
      .endObject();

  j.beginObject("fs").integer("total", LittleFS.totalBytes()).integer("used", LittleFS.usedBytes()).endObject();

  j.beginObject("net").str("host", _cfg.hostname).str("mac", WiFi.macAddress().c_str());
  j.beginObject("sta").boolean("up", staUp);
  if (staUp)
    j.str("ssid", WiFi.SSID().c_str())
        .str("ip", WiFi.localIP().toString().c_str())
        .str("gw", WiFi.gatewayIP().toString().c_str())
        .integer("rssi", WiFi.RSSI())
        .integer("ch", WiFi.channel());
  j.endObject();
  j.beginObject("ap").boolean("on", apOn);
  if (apOn)
    j.str("ip", WiFi.softAPIP().toString().c_str()).integer("clients", WiFi.softAPgetStationNum());
  j.endObject();
  j.endObject();

  j.integer("event_clients", eventClients());
  j.endObject();

  if (j.ok())
    sendJson(req, 200, buf);
  else
    sendError(req, 500, "response too large");
  free(buf);
}

void WebPortal::handleLogs(AsyncWebServerRequest *req)
{
  LogRing &logs = *_cfg.logs;
  uint32_t first = logs.first();
  uint32_t next = logs.next();
  uint32_t from = first;
  const AsyncWebParameter *p = req->getParam("from");
  if (p)
  {
    uint32_t v = strtoul(p->value().c_str(), nullptr, 10);
    if (v > from)
      from = v > next ? next : v;
  }

  char *buf = (char *)malloc(kLogsJsonCap);
  if (!buf)
  {
    sendError(req, 503, "out of memory");
    return;
  }
  char line[kLogLineCap];
  JsonWriter j(buf, kLogsJsonCap);
  j.beginObject().integer("first", first).beginArray("lines");
  uint32_t seq = from;
  // Leave room for one escaped line plus the closing part.
  while (seq < next && j.remaining() > 2 * kLogLineCap + 64)
  {
    if (logs.get(seq, line, sizeof(line)))
      j.beginArray().integer(nullptr, seq).str(nullptr, line).endArray();
    seq++;
  }
  j.endArray().integer("next", seq).boolean("more", seq < next).endObject();

  if (j.ok())
    sendJson(req, 200, buf);
  else
    sendError(req, 500, "response too large");
  free(buf);
}

void WebPortal::handleOtaChunk(AsyncWebServerRequest *req, size_t index, uint8_t *data, size_t len, bool final)
{
  if (index == 0)
  {
    if (_otaActive)
      return; // another upload owns the updater; handleOtaDone answers 409

    _otaReq = req;
    _otaActive = true;
    _otaFailed = false;
    _otaError[0] = '\0';
    _otaBytes = 0;
    req->onDisconnect([this, req]() {
      if (_otaReq == req)
      {
        Update.abort();
        _otaReq = nullptr;
        _otaActive = false;
      }
    });

    if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH))
    {
      _otaFailed = true;
      snprintf(_otaError, sizeof(_otaError), "begin: %s", Update.errorString());
      return;
    }
    const AsyncWebParameter *md5 = req->getParam("md5");
    if (md5 && !Update.setMD5(md5->value().c_str()))
    {
      _otaFailed = true;
      snprintf(_otaError, sizeof(_otaError), "md5 parameter invalid");
      Update.abort();
      return;
    }
  }

  if (req != _otaReq || _otaFailed)
    return;

  if (len && Update.write(data, len) != len)
  {
    _otaFailed = true;
    snprintf(_otaError, sizeof(_otaError), "write at %lu: %s", (unsigned long)_otaBytes, Update.errorString());
    Update.abort();
    return;
  }
  _otaBytes += len;

  if (final && !Update.end(true))
  {
    _otaFailed = true;
    snprintf(_otaError, sizeof(_otaError), "end: %s", Update.errorString());
  }
}

void WebPortal::handleOtaDone(AsyncWebServerRequest *req)
{
  if (req != _otaReq)
  {
    if (_otaActive)
      sendError(req, 409, "another update is in progress");
    else
      sendError(req, 400, "no firmware file in request");
    return;
  }
  _otaReq = nullptr;
  _otaActive = false;

  if (_otaFailed || !Update.isFinished())
  {
    if (!_otaFailed)
    {
      Update.abort();
      snprintf(_otaError, sizeof(_otaError), "upload incomplete");
    }
    sendError(req, 400, _otaError);
    return;
  }

  char buf[96];
  snprintf(buf, sizeof(buf), "{\"ok\":true,\"bytes\":%lu,\"reboot\":true}", (unsigned long)_otaBytes);
  sendJson(req, 200, buf);
  requestReboot();
}

void WebPortal::handleNotFound(AsyncWebServerRequest *req)
{
  if (req->method() == HTTP_OPTIONS)
  {
    req->send(204); // CORS preflight
    return;
  }
  const String &url = req->url();
  if (url.startsWith("/api/"))
  {
    sendError(req, 404, "not found");
    return;
  }
  if (req->method() == HTTP_GET && sendAsset(req, url.c_str()))
    return;
  req->send(404, "text/plain", "not found");
}

bool WebPortal::sendAsset(AsyncWebServerRequest *req, const char *path)
{
  for (size_t i = 0; i < _assetCount; i++)
  {
    const Asset &a = _assets[i];
    if (strcmp(a.path, path) != 0)
      continue;
    AsyncWebServerResponse *r = req->beginResponse(200, a.mime, a.data, a.len);
    if (a.gzip)
      r->addHeader("Content-Encoding", "gzip");
    r->addHeader("Cache-Control", "no-cache");
    req->send(r);
    return true;
  }
  return false;
}

void WebPortal::pushLogs()
{
  if (!_cfg.logs || !_events)
    return;
  const uint32_t next = _cfg.logs->next();
  if (_events->count() == 0)
  {
    _logSent = next; // new listeners get new lines; history comes from /api/logs
    return;
  }
  const uint32_t first = _cfg.logs->first();
  if (_logSent < first)
    _logSent = first;

  char line[kLogLineCap];
  for (uint16_t n = 0; _logSent < next && n < _cfg.logBurst; n++)
  {
    if (_cfg.logs->get(_logSent, line, sizeof(line)) &&
        _events->send(line, "log", _logSent) == AsyncEventSource::DISCARDED)
      return; // every client queue full: retry this line next time
    _logSent++;
  }
}

#endif
