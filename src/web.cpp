#include "web.h"
#include "canbus.h"
#include "engine.h"
#include "settings.h"
#include "uds.h"
#include "rdc.h"
#include "idrive.h"
#include <AsyncJson.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <Update.h>

static AsyncWebServer server(80);
static AsyncWebSocket ws("/ws");
static volatile bool s_rebootAt = false;
static uint32_t s_rebootMs = 0;

static const char FALLBACK_HTML[] PROGMEM = R"html(<!doctype html><meta name=viewport content="width=device-width">
<title>Wakey</title><body style="font-family:system-ui;background:#111;color:#eee;padding:24px">
<h2>Wakey is running, but the web files are missing</h2>
<p>Upload the filesystem image once: <code>pio run -t uploadfs</code></p>
<p>Or upload <code>littlefs.bin</code> here:</p>
<form method=post action="/api/update?fs=1" enctype=multipart/form-data>
<input type=file name=f><button>Upload filesystem</button></form></body>)html";

// ------------------------------------------------------------------ helpers
static void sendJson(AsyncWebServerRequest *req, JsonDocument &doc, int code = 200) {
  AsyncResponseStream *res = req->beginResponseStream("application/json");
  res->setCode(code);
  serializeJson(doc, *res);
  req->send(res);
}
static void ok(AsyncWebServerRequest *req) { req->send(200, "application/json", "{\"ok\":true}"); }
static void fail(AsyncWebServerRequest *req, const String &err, int code = 400) {
  JsonDocument d;
  d["ok"] = false;
  d["error"] = err;
  sendJson(req, d, code);
}
static void onJson(const char *path, std::function<void(AsyncWebServerRequest *, JsonObject)> fn) {
  auto *h = new AsyncCallbackJsonWebHandler(path, [fn](AsyncWebServerRequest *req, JsonVariant &json) {
    fn(req, json.as<JsonObject>());
  });
  h->setMaxContentLength(16384);
  server.addHandler(h);
}
static bool safeName(const String &n) {
  if (n.isEmpty() || n.length() > 48) return false;
  for (char c : n)
    if (!(isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.')) return false;
  return n.indexOf("..") < 0;
}
static uint32_t parseId(JsonVariantConst v) {
  if (v.is<const char *>()) return strtoul(v.as<const char *>(), nullptr, 16);
  return v.as<uint32_t>();
}

// Accumulate a raw request body (for profile save) in _tempObject.
struct Body { size_t len; char data[]; };
static void bodyCollector(AsyncWebServerRequest *req, uint8_t *data, size_t len, size_t index, size_t total) {
  if (total > 65536) return;
  if (index == 0) {
    req->_tempObject = malloc(sizeof(Body) + total + 1);
    if (req->_tempObject) ((Body *)req->_tempObject)->len = total;
  }
  Body *b = (Body *)req->_tempObject;
  if (!b) return;
  memcpy(b->data + index, data, len);
  if (index + len == total) b->data[total] = 0;
}

static void listDir(const char *dir, JsonArray out, const char *suffix) {
  File d = LittleFS.open(dir);
  if (!d || !d.isDirectory()) return;
  for (File f = d.openNextFile(); f; f = d.openNextFile()) {
    String n = f.name();
    if (suffix && !n.endsWith(suffix)) continue;
    JsonObject o = out.add<JsonObject>();
    o["name"] = suffix ? n.substring(0, n.length() - strlen(suffix)) : n;
    o["size"] = f.size();
  }
}

// ------------------------------------------------------------------ routes
static void setupRoutes() {
  // ---- simulation
  server.on("/api/profile", HTTP_GET, [](AsyncWebServerRequest *req) {
    JsonDocument d;
    engine::profileJson(d);
    sendJson(req, d);
  });
  server.on("/api/status", HTTP_GET, [](AsyncWebServerRequest *req) {
    JsonDocument d;
    engine::statusJson(d);
    rdc::statusJson(d["rdc"].to<JsonObject>());
    idrive::statusJson(d["idrive"].to<JsonObject>());
    sendJson(req, d);
  });
  // ---- iDrive controller (ZBE) emulation
  onJson("/api/idrive", [](AsyncWebServerRequest *req, JsonObject j) {
    if (!j["enabled"].isNull() || !j["bus"].isNull())
      idrive::configure(j["enabled"] | false, (uint8_t)(j["bus"] | 0));
    if (!j["rotate"].isNull()) idrive::rotate((int16_t)j["rotate"].as<int>());
    if (!j["cat"].isNull())
      idrive::button((uint8_t)strtoul(j["cat"] | "0", nullptr, 16),
                     (uint8_t)strtoul(j["sel"] | "0", nullptr, 16), j["down"] | false);
    ok(req);
  });
  // ---- RDC / TPMS emulation (live, no reboot)
  onJson("/api/rdc", [](AsyncWebServerRequest *req, JsonObject j) {
    Settings &s = g_settings;
    if (!j["enabled"].isNull()) s.rdcEmulate = j["enabled"];
    JsonArray pr = j["pressure"];   // bar, FL FR RL RR
    for (int i = 0; i < 4 && i < (int)pr.size(); i++) {
      float bar = pr[i].as<float>();
      if (bar < 0) bar = 0; if (bar > 6.3) bar = 6.3;
      s.rdcPressure[i] = (uint16_t)(bar * 1000 + 0.5f);
    }
    JsonArray tp = j["temp"];       // °C
    for (int i = 0; i < 4 && i < (int)tp.size(); i++) {
      int t = tp[i].as<int>();
      if (t < -40) t = -40; if (t > 120) t = 120;
      s.rdcTemp[i] = (int8_t)t;
    }
    rdc::configure(s.rdcEmulate, s.rdcPressure, s.rdcTemp);
    settingsSave();
    ok(req);
  });
  onJson("/api/sim", [](AsyncWebServerRequest *req, JsonObject j) {
    engine::setSim(j["on"] | false);
    ok(req);
  });
  onJson("/api/drive", [](AsyncWebServerRequest *req, JsonObject j) {
    if (j["on"] | false) engine::setSim(true);   // driving needs the bus running
    engine::setDrive(j["on"] | false);
    ok(req);
  });
  onJson("/api/ignition", [](AsyncWebServerRequest *req, JsonObject j) {
    String err;
    if (j["sim"].is<bool>()) engine::setSim(j["sim"]);
    if (!engine::setIgnition(j["state"] | "", err)) return fail(req, err);
    ok(req);
  });
  onJson("/api/control", [](AsyncWebServerRequest *req, JsonObject j) {
    String err;
    if (!engine::setControl(j["key"] | "", j["value"], err)) return fail(req, err);
    ok(req);
  });
  onJson("/api/message", [](AsyncWebServerRequest *req, JsonObject j) {
    int en = j["enabled"].isNull() ? -1 : (j["enabled"].as<bool>() ? 1 : 0);
    int bus = j["bus"].isNull() ? -1 : j["bus"].as<int>();
    if (!engine::setMessage(j["index"] | -1, en, bus)) return fail(req, "bad index");
    if (j["send"] | false) engine::sendMessageNow(j["index"] | -1);
    ok(req);
  });

  // ---- raw frames
  onJson("/api/send", [](AsyncWebServerRequest *req, JsonObject j) {
    Frame f{};
    f.bus = j["bus"] | 0;
    f.id = parseId(j["id"]);
    if ((j["ext"] | false) || f.id > 0x7FF) f.flags |= FF_EXT;
    f.dlc = parseHexBytes(j["data"] | "", f.data, 8);
    if (!j["dlc"].isNull()) f.dlc = min(8, j["dlc"].as<int>());
    uint32_t period = j["period"] | 0;
    if (period) {
      if (engine::addPeriodic(f, period) < 0) return fail(req, "max 32 periodic frames");
      return ok(req);
    }
    if (!engine::sendOnce(f)) return fail(req, "TX failed (listen-only, bus off or queue full)");
    ok(req);
  });
  onJson("/api/periodic/delete", [](AsyncWebServerRequest *req, JsonObject j) {
    if (!engine::removePeriodic(j["index"] | -1)) return fail(req, "bad index");
    ok(req);
  });

  // ---- diagnostics (UDS, BMW addressing)
  onJson("/api/uds", [](AsyncWebServerRequest *req, JsonObject j) {
    String err;
    uint8_t d[8];
    int n = parseHexBytes(j["data"] | "", d, 8);
    uint8_t ecu = strtoul(j["ecu"] | "0", nullptr, 16);
    uint8_t bus = j["bus"].isNull() ? 255 : (uint8_t)j["bus"].as<int>();
    if (!uds::request(ecu, bus, d, n, err)) return fail(req, err);
    ok(req);
  });
  server.on("/api/uds-scan", HTTP_POST, [](AsyncWebServerRequest *req) {
    String err;
    uds::scanVin(err);
    ok(req);
  });
  server.on("/api/uds-clear", HTTP_POST, [](AsyncWebServerRequest *req) {
    uds::clear();
    ok(req);
  });

  // ---- profiles
  server.on("/api/profiles", HTTP_GET, [](AsyncWebServerRequest *req) {
    JsonDocument d;
    d["active"] = engine::profileName();
    listDir("/profiles", d["profiles"].to<JsonArray>(), ".json");
    sendJson(req, d);
  });
  onJson("/api/profile/load", [](AsyncWebServerRequest *req, JsonObject j) {
    String name = j["name"] | "", err;
    if (!safeName(name)) return fail(req, "bad name");
    if (!engine::loadProfile(name, err)) return fail(req, err);
    g_settings.profile = name;
    settingsSave();
    ok(req);
  });
  server.on(
      "/api/profile/save", HTTP_POST,
      [](AsyncWebServerRequest *req) {
        Body *b = (Body *)req->_tempObject;
        String name = req->hasParam("name") ? req->getParam("name")->value() : "";
        if (!b) return fail(req, "empty body (max 64 KB)");
        if (!safeName(name)) return fail(req, "bad name (letters, digits, - _ .)");
        String err;
        if (!engine::validateProfile(b->data, b->len, err)) return fail(req, err);
        LittleFS.mkdir("/profiles");
        File f = LittleFS.open("/profiles/" + name + ".json", "w");
        if (!f) return fail(req, "write failed", 500);
        f.write((const uint8_t *)b->data, b->len);
        f.close();
        if (name == engine::profileName()) engine::loadProfile(name, err);
        ok(req);
      },
      nullptr, bodyCollector);
  onJson("/api/profile/delete", [](AsyncWebServerRequest *req, JsonObject j) {
    String name = j["name"] | "";
    if (!safeName(name) || name == engine::profileName()) return fail(req, "cannot delete the active profile");
    LittleFS.remove("/profiles/" + name + ".json");
    ok(req);
  });

  // ---- logs + replay
  server.on("/api/logs", HTTP_GET, [](AsyncWebServerRequest *req) {
    JsonDocument d;
    listDir("/logs", d["logs"].to<JsonArray>(), nullptr);
    d["fsUsed"] = LittleFS.usedBytes();
    d["fsTotal"] = LittleFS.totalBytes();
    sendJson(req, d);
  });
  server.on(
      "/api/logs", HTTP_POST, [](AsyncWebServerRequest *req) { ok(req); },
      [](AsyncWebServerRequest *req, const String &filename, size_t index, uint8_t *data, size_t len, bool final) {
        static File up;
        if (index == 0) {
          String n = filename;
          n.replace(" ", "_");
          if (!safeName(n)) n = "upload.log";
          LittleFS.mkdir("/logs");
          up = LittleFS.open("/logs/" + n, "w");
        }
        if (up) up.write(data, len);
        if (final && up) up.close();
      });
  onJson("/api/log-delete", [](AsyncWebServerRequest *req, JsonObject j) {
    String name = j["name"] | "";
    if (!safeName(name)) return fail(req, "bad name");
    LittleFS.remove("/logs/" + name);
    ok(req);
  });
  onJson("/api/replay", [](AsyncWebServerRequest *req, JsonObject j) {
    String name = j["name"] | "", err;
    if (!safeName(name)) return fail(req, "bad name");
    if (!engine::replayStart("/logs/" + name, j["mode"] | 0, j["loop"] | false, j["skipSim"] | true,
                             j["speed"] | 1.0f, err))
      return fail(req, err);
    ok(req);
  });
  server.on("/api/replay-stop", HTTP_POST, [](AsyncWebServerRequest *req) {
    engine::replayStop();
    ok(req);
  });

  // ---- system
  onJson("/api/time", [](AsyncWebServerRequest *req, JsonObject j) {
    engine::setClock(j["epoch"] | 0, j["tz"] | 0);
    ok(req);
  });
  server.on("/api/selftest", HTTP_POST, [](AsyncWebServerRequest *req) {
    engine::selfTestStart();
    ok(req);
  });
  server.on("/api/settings", HTTP_GET, [](AsyncWebServerRequest *req) {
    const Settings &s = g_settings;
    JsonDocument d;
    d["wifiMode"] = s.wifiMode;
    d["apSsid"] = s.apSsid;
    d["staSsid"] = s.staSsid;
    d["hostname"] = s.hostname;
    d["mcpOscMHz"] = s.mcpOscMHz;
    d["autostart"] = s.autostart;
    d["autoIgnition"] = s.autoIgnition;
    d["profile"] = s.profile;
    for (int b = 0; b < 2; b++) {
      JsonObject o = d["bus"].add<JsonObject>();
      o["name"] = s.busName[b];
      o["bitrate"] = s.bitrate[b];
      o["listen"] = s.listenOnly[b];
    }
    d["ip"] = WiFi.getMode() == WIFI_AP ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
    d["version"] = WAKEY_VERSION;
    sendJson(req, d);
  });
  onJson("/api/settings", [](AsyncWebServerRequest *req, JsonObject j) {
    Settings &s = g_settings;
    if (!j["wifiMode"].isNull()) s.wifiMode = j["wifiMode"];
    if (j["apSsid"].is<const char *>() && strlen(j["apSsid"]) > 0) s.apSsid = j["apSsid"].as<const char *>();
    if (j["apPass"].is<const char *>() && strlen(j["apPass"]) >= 8) s.apPass = j["apPass"].as<const char *>();
    if (j["staSsid"].is<const char *>()) s.staSsid = j["staSsid"].as<const char *>();
    if (j["staPass"].is<const char *>() && strlen(j["staPass"]) > 0) s.staPass = j["staPass"].as<const char *>();
    if (j["hostname"].is<const char *>()) s.hostname = j["hostname"].as<const char *>();
    if (!j["mcpOscMHz"].isNull()) s.mcpOscMHz = j["mcpOscMHz"] == 20 ? 20 : 40;
    if (!j["autostart"].isNull()) s.autostart = j["autostart"];
    if (j["autoIgnition"].is<const char *>()) s.autoIgnition = j["autoIgnition"].as<const char *>();
    JsonArray bus = j["bus"];
    for (int b = 0; b < 2 && b < (int)bus.size(); b++) {
      if (bus[b]["name"].is<const char *>()) s.busName[b] = bus[b]["name"].as<const char *>();
      if (!bus[b]["bitrate"].isNull()) s.bitrate[b] = bus[b]["bitrate"];
      if (!bus[b]["listen"].isNull()) s.listenOnly[b] = bus[b]["listen"];
    }
    settingsSave();
    if (j["reboot"] | true) {
      s_rebootMs = millis() + 600;
      s_rebootAt = true;
    }
    ok(req);
  });
  server.on("/api/reboot", HTTP_POST, [](AsyncWebServerRequest *req) {
    s_rebootMs = millis() + 300;
    s_rebootAt = true;
    ok(req);
  });

  // ---- OTA: firmware.bin, or littlefs.bin with ?fs=1
  server.on(
      "/api/update", HTTP_POST,
      [](AsyncWebServerRequest *req) {
        bool good = !Update.hasError();
        req->send(good ? 200 : 500, "text/plain", good ? "OK, rebooting" : Update.errorString());
        if (good) { s_rebootMs = millis() + 800; s_rebootAt = true; }
      },
      [](AsyncWebServerRequest *req, const String &, size_t index, uint8_t *data, size_t len, bool final) {
        if (index == 0) {
          bool fs = req->hasParam("fs");
          if (fs) LittleFS.end();
          Update.begin(UPDATE_SIZE_UNKNOWN, fs ? U_SPIFFS : U_FLASH);
        }
        if (Update.isRunning()) Update.write(data, len);
        if (final) Update.end(true);
      });

  // ---- static
  server.serveStatic("/profiles/", LittleFS, "/profiles/").setCacheControl("no-cache");
  server.serveStatic("/logs/", LittleFS, "/logs/");
  if (LittleFS.exists("/www/index.html")) {
    server.serveStatic("/", LittleFS, "/www/").setDefaultFile("index.html").setCacheControl("no-cache");
  } else {
    server.on("/", HTTP_GET, [](AsyncWebServerRequest *req) { req->send(200, "text/html", FALLBACK_HTML); });
  }
  server.onNotFound([](AsyncWebServerRequest *req) { req->send(404, "text/plain", "not found"); });
}

static void onWsEvent(AsyncWebSocket *, AsyncWebSocketClient *client, AwsEventType type, void *arg, uint8_t *data,
                      size_t len) {
  if (type == WS_EVT_CONNECT) {
    client->setCloseClientOnQueueFull(false);
  } else if (type == WS_EVT_DATA) {
    AwsFrameInfo *info = (AwsFrameInfo *)arg;
    if (info->opcode != WS_TEXT || !info->final || info->index != 0 || len > 512) return;
    JsonDocument d;
    if (deserializeJson(d, data, len)) return;
    String t = d["t"] | "";
    if (t == "time") engine::setClock(d["epoch"] | 0, d["tz"] | 0);
  }
}

void webBegin() {
  ws.onEvent(onWsEvent);
  server.addHandler(&ws);
  setupRoutes();
  DefaultHeaders::Instance().addHeader("Access-Control-Allow-Origin", "*");
  server.begin();
}

// Called from loop(): stream sniffed frames + periodic status.
void webLoop() {
  static uint8_t buf[512 * sizeof(Frame)];
  static uint32_t lastFrames = 0, lastStatus = 0, lastClean = 0;
  const uint32_t now = millis();

  if (now - lastFrames >= 40) {
    lastFrames = now;
    size_t n = 0;
    Frame f;
    while (n < 512 && xQueueReceive(g_sniffQ, &f, 0) == pdTRUE) memcpy(buf + n++ * sizeof(Frame), &f, sizeof f);
    if (n && ws.count()) {
      if (ws.availableForWriteAll()) ws.binaryAll(buf, n * sizeof(Frame));
      else g_sniffDrops += n;
    }
  }
  if (now - lastStatus >= 250 && ws.count()) {
    lastStatus = now;
    JsonDocument d;
    engine::statusJson(d);
    uds::statusJson(d["uds"].to<JsonObject>());
    String s;
    serializeJson(d, s);
    ws.textAll(s);
  }
  if (now - lastClean >= 2000) {
    lastClean = now;
    ws.cleanupClients();
  }
  if (s_rebootAt && (int32_t)(now - s_rebootMs) >= 0) ESP.restart();
}
