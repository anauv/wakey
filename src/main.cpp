// Wakey – BMW bench ignition / CAS simulator + dual CAN sniffer
// Hardware: LilyGO T-2CAN-FD (ESP32-S3, MCP2518FD + TWAI, isolated transceivers)
#include <Arduino.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <WiFi.h>
#include "canbus.h"
#include "engine.h"
#include "pins.h"
#include "settings.h"
#include "web.h"
#include "uds.h"
#include "rdc.h"
#include "idrive.h"

static void startWifi() {
  const Settings &s = g_settings;
  WiFi.setHostname(s.hostname.c_str());
  bool sta = false;
  if (s.wifiMode == 1 && s.staSsid.length()) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(s.staSsid.c_str(), s.staPass.c_str());
    Serial.printf("[WiFi] joining '%s'", s.staSsid.c_str());
    for (int i = 0; i < 60 && WiFi.status() != WL_CONNECTED; i++) { delay(250); Serial.print('.'); }
    sta = WiFi.status() == WL_CONNECTED;
    Serial.println(sta ? " connected" : " failed, falling back to AP");
  }
  if (sta) {
    Serial.printf("[WiFi] http://%s/  (http://%s.local/)\n", WiFi.localIP().toString().c_str(), s.hostname.c_str());
  } else {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(s.apSsid.c_str(), s.apPass.c_str());
    Serial.printf("[WiFi] AP '%s' pass '%s'  ->  http://%s/\n", s.apSsid.c_str(), s.apPass.c_str(),
                  WiFi.softAPIP().toString().c_str());
  }
  WiFi.setSleep(false);
  if (MDNS.begin(s.hostname.c_str())) MDNS.addService("http", "tcp", 80);
}

static void loadStartupProfile() {
  String err;
  if (engine::loadProfile(g_settings.profile, err)) return;
  Serial.printf("[profile] %s\n", err.c_str());
  File d = LittleFS.open("/profiles");
  for (File f = d ? d.openNextFile() : File(); f; f = d.openNextFile()) {
    String n = f.name();
    if (!n.endsWith(".json")) continue;
    n.remove(n.length() - 5);
    if (engine::loadProfile(n, err)) { Serial.printf("[profile] fell back to %s\n", n.c_str()); return; }
  }
  Serial.println("[profile] no valid profile found – upload the filesystem image");
}

// BOOT button: short press = toggle sending, hold 6 s = reset settings
static void pollButton() {
  static uint32_t downAt = 0;
  static bool wasDown = false;
  bool down = digitalRead(PIN_BOOT) == LOW;
  if (down && !wasDown) downAt = millis();
  if (!down && wasDown) {
    uint32_t held = millis() - downAt;
    if (held > 6000) {
      Serial.println("[button] factory reset of settings");
      settingsReset();
      ESP.restart();
    } else if (held > 40) {
      engine::setSim(!engine::simOn());
      Serial.printf("[button] sending %s\n", engine::simOn() ? "ON" : "OFF");
    }
  }
  wasDown = down;
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.printf("\nWakey %s – BMW bench ignition simulator\n", WAKEY_VERSION);
  pinMode(PIN_BOOT, INPUT_PULLUP);
  if (!LittleFS.begin(true)) Serial.println("[fs] LittleFS mount failed");
  settingsLoad();
  engine::begin();
  const Settings &s = g_settings;
  canInit(s.bitrate[0], s.listenOnly[0], s.mcpOscMHz, s.bitrate[1], s.listenOnly[1]);
  uds::begin();
  rdc::begin();
  rdc::configure(s.rdcEmulate, s.rdcPressure, s.rdcTemp);
  idrive::begin();
  loadStartupProfile();
  startWifi();
  webBegin();
  if (s.autostart) {
    String err;
    if (s.autoIgnition.length() && !engine::setIgnition(s.autoIgnition, err))
      Serial.printf("[power-up] ignition '%s': %s\n", s.autoIgnition.c_str(), err.c_str());
    Serial.printf("[power-up] sending on, ignition %s\n", s.autoIgnition.length() ? s.autoIgnition.c_str() : "(profile default)");
    engine::setSim(true);
  }
}

void loop() {
  webLoop();
  pollButton();
  delay(2);
}
