// iDrive controller (ZBE) emulator.
//
// The ZBE continuously streams its status: 0x264 (rotary), 0x267 (buttons),
// plus a 0x273/0x277 heartbeat. The head unit only reacts while this stream is
// present, so this is a continuous sender, not one-shot frames.
//
// Protocol decoded from a real ZBE capture (docs: see commit):
//   0x264  E1 FD <cnt++> <lo> <hi> 1E   rotation = int16(hi,lo) - 0x8000
//   0x267  E1 FD <cnt++> <state> <cat> <sel>   state 1=press/0=release,
//          cat 0xC0=button / 0xDE=centre(OK) / 0xDD=stick, sel = button bit
//   0x273  1D E1 00 F0 FF 7F DE <cnt++>        heartbeat
//   0x277  E1 9D <cnt> FF                       heartbeat (shares 0x273 counter)
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

namespace idrive {

void begin();
void configure(bool enabled, uint8_t bus);
void rotate(int16_t delta);                       // +clockwise / -counter-clockwise
void button(uint8_t cat, uint8_t sel, bool down); // cat 0xC0/0xDE/0xDD
void statusJson(JsonObject o);

}  // namespace idrive
