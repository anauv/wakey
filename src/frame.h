#pragma once
#include <Arduino.h>

enum : uint8_t { BUS_A = 0, BUS_B = 1, BUS_COUNT = 2 };
enum : uint8_t { DIR_RX = 0, DIR_TX = 1 };
enum : uint8_t { FF_EXT = 0x01, FF_RTR = 0x02 };

// 20 bytes, sent as-is over the WebSocket (little endian)
struct __attribute__((packed)) Frame {
  uint32_t ts_us;     // micros() at RX/TX
  uint32_t id;
  uint8_t  bus;       // BUS_A / BUS_B
  uint8_t  dir;       // DIR_RX / DIR_TX
  uint8_t  dlc;
  uint8_t  flags;     // FF_*
  uint8_t  data[8];
};
static_assert(sizeof(Frame) == 20, "Frame must be 20 bytes");

// Parse "12 34 AB" / "1234AB" / "12,34" into bytes. Returns count (max 8).
inline int parseHexBytes(const char *s, uint8_t *out, int maxLen = 8) {
  int n = 0, nib = -1;
  for (; *s && n < maxLen; s++) {
    char c = *s; int v;
    if (c >= '0' && c <= '9') v = c - '0';
    else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
    else { if (nib >= 0) { out[n++] = nib; nib = -1; } continue; }
    if (nib < 0) nib = v; else { out[n++] = (nib << 4) | v; nib = -1; }
  }
  if (nib >= 0 && n < maxLen) out[n++] = nib;
  return n;
}
