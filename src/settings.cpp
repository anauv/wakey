#include "settings.h"
#include <Preferences.h>
#include <WiFi.h>

Settings g_settings;
static Preferences prefs;

static String defaultSsid() {
  uint8_t mac[6];
  WiFi.macAddress(mac);
  char b[16];
  snprintf(b, sizeof b, "Wakey-%02X%02X", mac[4], mac[5]);
  return b;
}

void settingsLoad() {
  prefs.begin("wakey", true);
  Settings &s = g_settings;
  s.wifiMode = prefs.getUChar("wifiMode", 0);
  s.apSsid = prefs.getString("apSsid", defaultSsid());
  s.apPass = prefs.getString("apPass", "wakeybench");
  s.staSsid = prefs.getString("staSsid", "");
  s.staPass = prefs.getString("staPass", "");
  s.hostname = prefs.getString("host", "wakey");
  s.bitrate[0] = prefs.getULong("brA", 500000);
  s.bitrate[1] = prefs.getULong("brB", 500000);
  s.listenOnly[0] = prefs.getBool("loA", false);
  s.listenOnly[1] = prefs.getBool("loB", false);
  s.busName[0] = prefs.getString("nameA", "K-CAN2");
  s.busName[1] = prefs.getString("nameB", "PT-CAN");
  s.mcpOscMHz = prefs.getUChar("osc", 40);
  s.profile = prefs.getString("profile", "bmw-f-zgw-bench");
  // keys renamed in 0.1.2 so the new default (send KL15 on power-up) also applies to boards with saved settings
  s.autostart = prefs.getBool("autoTx", true);
  s.autoIgnition = prefs.getString("autoIgn2", "kl15");
  s.rdcEmulate = prefs.getBool("rdcEmu", false);
  for (int i = 0; i < 4; i++) {
    char k[8];
    snprintf(k, sizeof k, "rdcP%d", i); s.rdcPressure[i] = prefs.getUShort(k, 2500);
    snprintf(k, sizeof k, "rdcT%d", i); s.rdcTemp[i] = (int8_t)prefs.getChar(k, 25);
  }
  prefs.end();
  if (s.apPass.length() < 8) s.apPass = "wakeybench";
}

void settingsSave() {
  prefs.begin("wakey", false);
  const Settings &s = g_settings;
  prefs.putUChar("wifiMode", s.wifiMode);
  prefs.putString("apSsid", s.apSsid);
  prefs.putString("apPass", s.apPass);
  prefs.putString("staSsid", s.staSsid);
  prefs.putString("staPass", s.staPass);
  prefs.putString("host", s.hostname);
  prefs.putULong("brA", s.bitrate[0]);
  prefs.putULong("brB", s.bitrate[1]);
  prefs.putBool("loA", s.listenOnly[0]);
  prefs.putBool("loB", s.listenOnly[1]);
  prefs.putString("nameA", s.busName[0]);
  prefs.putString("nameB", s.busName[1]);
  prefs.putUChar("osc", s.mcpOscMHz);
  prefs.putString("profile", s.profile);
  prefs.putBool("autoTx", s.autostart);
  prefs.putString("autoIgn2", s.autoIgnition);
  prefs.putBool("rdcEmu", s.rdcEmulate);
  for (int i = 0; i < 4; i++) {
    char k[8];
    snprintf(k, sizeof k, "rdcP%d", i); prefs.putUShort(k, s.rdcPressure[i]);
    snprintf(k, sizeof k, "rdcT%d", i); prefs.putChar(k, s.rdcTemp[i]);
  }
  prefs.end();
}

void settingsReset() {
  prefs.begin("wakey", false);
  prefs.clear();
  prefs.end();
  g_settings = Settings();
  settingsLoad();
}
