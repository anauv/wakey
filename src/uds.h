// Minimal UDS client with BMW addressing (F-series):
//   request  ID 0x6F1, data[0] = ECU address, then ISO-TP
//   response ID 0x600 + ECU address, data[0] = 0xF1 (tester)
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

namespace uds {

void begin();
// Queue a request (payload up to 6 bytes, e.g. 22 F1 90). bus 0/1, or 255 = try A then B.
bool request(uint8_t ecu, uint8_t bus, const uint8_t *payload, uint8_t len, String &err);
// Read the VIN (DID F190) from all known F-series modules on both buses.
bool scanVin(String &err);
void clear();
void statusJson(JsonObject o);

}  // namespace uds
