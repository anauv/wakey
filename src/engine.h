// Wakey simulation engine: loads a JSON vehicle profile, keeps the control
// state (ignition, speed, ...) and transmits the profile's periodic frames.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include <vector>
#include "frame.h"

namespace engine {

void begin();                                   // start scheduler task
bool loadProfile(const String &name, String &err);   // /profiles/<name>.json
bool validateProfile(const char *json, size_t len, String &err);
String profileName();

void setSim(bool on);                           // master TX switch
bool simOn();
void setDrive(bool on);                         // random drive simulator (animates speed/rpm/...)
bool driveOn();
bool setControl(const String &key, JsonVariantConst value, String &err);
bool setIgnition(const String &state, String &err);
bool setMessage(int index, int enabled, int bus);   // -1 = leave unchanged
bool sendMessageNow(int index);                     // event frames: send on the next tick

bool sendOnce(Frame f);
int  addPeriodic(const Frame &f, uint32_t periodMs);
bool removePeriodic(int index);

bool replayStart(const String &path, uint8_t busMode, bool loop, bool skipSim, float speed, String &err);
void replayStop();

void selfTestStart();
void setClock(uint32_t epoch, int tzMinutes);

void profileJson(JsonDocument &doc);            // static description (controls, messages)
void statusJson(JsonDocument &doc);             // live state
uint32_t profileRev();

}  // namespace engine
