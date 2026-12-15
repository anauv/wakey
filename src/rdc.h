// RDC (tyre pressure / TPMS) UDS responder.
//
// On F-series the real per-wheel pressure/temperature is NOT broadcast; the
// KOMBI/head unit reads it from the RDC module over UDS. This module emulates
// that RDC so the tyre-pressure screen shows values on the bench.
//
// Extracted from ISTA (SGBD rdc_01.prg, variant RDC_LC): RDC diagnostic
// address 0x20, service 0x22 ReadDataByIdentifier, DID 0xDCC1 (measurement
// block 1). Per wheel: pressure s16 big-endian bar = raw/1000; temperature s8
// in °C. Wheel order RE0=FL, RE1=FR, RE2=RL, RE3=RR. See docs/RDC_TPMS.md.
//
// Requires RDC to be coded *present* in the KOMBI and head unit, otherwise
// nothing polls and the screen stays empty.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

namespace rdc {

void begin();
// enabled: answer RDC reads. pressure_mbar[4] = bar*1000 (2500 = 2.5 bar).
// temp_c[4] = tyre temperature in °C. Wheel order FL, FR, RL, RR.
void configure(bool enabled, const uint16_t pressure_mbar[4], const int8_t temp_c[4]);
void statusJson(JsonObject o);

}  // namespace rdc
