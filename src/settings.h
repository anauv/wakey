#pragma once
#include <Arduino.h>

struct Settings {
  // Wi-Fi: mode 0 = access point only, 1 = join network (falls back to AP)
  uint8_t wifiMode = 0;
  String apSsid;               // default "Wakey-XXXX"
  String apPass = "wakeybench"; // >= 8 chars
  String staSsid, staPass;
  String hostname = "wakey";    // http://wakey.local

  // CAN A = MCP2518FD, CAN B = ESP32 TWAI
  uint32_t bitrate[2] = {500000, 500000};
  bool listenOnly[2] = {false, false};
  String busName[2] = {"K-CAN2", "PT-CAN"};
  uint8_t mcpOscMHz = 40;      // T-2CAN-FD V1.0 has a 40 MHz crystal

  String profile = "bmw-f-zgw-bench";
  bool autostart = true;       // start sending on power-up
  String autoIgnition = "kl15"; // ignition state on power-up ("" = profile default)
};

extern Settings g_settings;
void settingsLoad();
void settingsSave();
void settingsReset();
