#pragma once
// Device web server core, independent of what the device measures.
//
// Routes it owns:
//   GET  /api/sys           firmware, chip, memory, flash/partitions, filesystem, network
//   GET  /api/logs?from=N   log lines with seq >= N: {"first","next","lines":[[seq,"text"],...]}
//   GET  /api/events        Server-Sent Events: "log" (id = seq) plus whatever the app sends
//   POST /api/ota           multipart firmware upload (field name free); optional md5 param.
//                           Reboots into the new image after the response.
//   POST /api/reboot
//   GET  /                  the app's index asset, or a built-in page with an update form
// Everything else under /api answers 404 JSON; other paths try the asset table.
// CORS is open (LAN device, no auth) so a UI dev server on a PC can call the API.
//
// Handlers run in the AsyncTCP task: app routes that touch app state must synchronise.
// run() must be called regularly from the app loop (log push, pending reboot).

#ifdef ARDUINO

#include <Arduino.h>
#include <ESPAsyncWebServer.h>

#include "LogRing.h"

class WebPortal
{
public:
  struct Asset
  {
    const char *path; // e.g. "/index.html"
    const char *mime;
    const uint8_t *data; // in flash, must stay valid
    size_t len;
    bool gzip; // data is gzip-compressed
  };

  struct Config
  {
    uint16_t port;
    const char *fwVersion;
    const char *hostname;
    LogRing *logs;          // may be null: no log routes / events
    uint16_t logBurst;      // max log events pushed per run()
    uint32_t rebootDelayMs; // after a reboot request or a finished update
  };

  bool begin(const Config &cfg);
  void run();

  AsyncWebServer &server() { return *_server; } // add app routes after begin()
  void setAssets(const Asset *assets, size_t count); // table must stay valid

  // SSE broadcast. Returns false if nobody is listening or every queue was full.
  bool event(const char *name, const char *data, uint32_t id = 0);
  size_t eventClients() const;

  void requestReboot(); // after rebootDelayMs, from run()
  bool updating() const { return _otaActive; }

  // Small helpers for app handlers.
  static void sendJson(AsyncWebServerRequest *req, int code, const char *json);
  static void sendError(AsyncWebServerRequest *req, int code, const char *msg);
  static void sendOk(AsyncWebServerRequest *req); // {"ok":true}

private:
  void handleSys(AsyncWebServerRequest *req);
  void handleLogs(AsyncWebServerRequest *req);
  void handleOtaChunk(AsyncWebServerRequest *req, size_t index, uint8_t *data, size_t len, bool final);
  void handleOtaDone(AsyncWebServerRequest *req);
  void handleNotFound(AsyncWebServerRequest *req);
  bool sendAsset(AsyncWebServerRequest *req, const char *path);
  void pushLogs();

  Config _cfg = {};
  AsyncWebServer *_server = nullptr;
  AsyncEventSource *_events = nullptr;
  uint32_t _appSize = 0; // bytes of the running image (computed once, it reads the flash)
  const Asset *_assets = nullptr;
  size_t _assetCount = 0;

  volatile bool _otaActive = false;
  AsyncWebServerRequest *_otaReq = nullptr; // the upload in progress
  bool _otaFailed = false;
  char _otaError[64] = "";
  uint32_t _otaBytes = 0;

  volatile bool _rebootReq = false;
  uint32_t _rebootAtMs = 0;
  uint32_t _logSent = 0; // next log seq to push as an event
};

#endif
