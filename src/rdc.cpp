#include "rdc.h"
#include "canbus.h"
#include "frame.h"
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>

namespace rdc {

static const uint8_t RDC_ADDR = 0x20;       // RDC diagnostic address (ISTA RDC_LC)
static const uint16_t RESP_ID = 0x600 + RDC_ADDR;  // 0x620

// Measurement-block layout (DID 0xDCC1), bytes after "62 DC Cx". See docs/RDC_TPMS.md.
//   +0  warnstatus1     u16
//   +2  betriebszustand u16
//   +4  fahrzeugzustand u16
//   +6  zustandskennung u16
//   +8  aussentemp      s8
//   per wheel (base 9 + w*14): id u32, pressure s16, temp s8, re-status u8,
//                              position u8, soll-pressure s16, soll-temp s8, life s16
//   +65 kilometerstand  u32
static const uint8_t BLOCK_LEN = 69;

struct Cfg {
  bool enabled = false;
  uint16_t press[4] = {2500, 2500, 2500, 2500};  // mbar (bar*1000)
  int8_t temp[4] = {25, 25, 25, 25};             // °C
};
static Cfg s_cfg;
static SemaphoreHandle_t s_cfgMx;

static QueueHandle_t s_rx;        // request + flow-control frames targeting RDC
static volatile uint32_t s_served = 0;
static volatile uint16_t s_lastDid = 0;
static volatile uint8_t s_lastReq = 0, s_lastBus = 0;

// RX hook: capture frames addressed to the RDC (data[0] == 0x20) on the diag range.
static void onRx(const Frame &f) {
  if (f.dir != DIR_RX || f.id < 0x600 || f.id > 0x6FF || f.dlc < 2 || f.data[0] != RDC_ADDR) return;
  xQueueSend(s_rx, &f, 0);
}

static bool sendRaw(uint8_t bus, uint8_t dest, const uint8_t *d, uint8_t n) {
  Frame f{};
  f.id = RESP_ID;
  f.bus = bus;
  f.dir = DIR_TX;
  f.dlc = n + 1;
  f.data[0] = dest;
  memcpy(f.data + 1, d, n);
  return canSend(f);
}

// Wait up to timeoutMs for a flow-control frame (data[1] high nibble == 3).
static bool waitFc(uint32_t timeoutMs, Frame &out) {
  uint32_t deadline = millis() + timeoutMs;
  while ((int32_t)(deadline - millis()) > 0) {
    if (xQueueReceive(s_rx, &out, pdMS_TO_TICKS(5)) != pdTRUE) continue;
    if (out.dlc >= 2 && (out.data[1] & 0xF0) == 0x30) return true;
  }
  return false;
}

// Fill the measurement block from the current config.
static void buildBlock(uint8_t *b) {
  memset(b, 0, BLOCK_LEN);
  Cfg c;
  xSemaphoreTake(s_cfgMx, portMAX_DELAY);
  c = s_cfg;
  xSemaphoreGive(s_cfgMx);

  b[8] = 20;  // outside temperature, °C
  for (int w = 0; w < 4; w++) {
    uint8_t *p = b + 9 + w * 14;
    p[0] = 0; p[1] = 0; p[2] = 0; p[3] = 1 + w;      // wheel-electronics id (non-zero => present)
    p[4] = c.press[w] >> 8; p[5] = c.press[w] & 0xFF; // pressure, big-endian mbar
    p[6] = (uint8_t)c.temp[w];                         // tyre temperature, °C
    p[7] = 0;                                          // electronics status OK
    p[8] = w;                                          // wheel position 0=FL 1=FR 2=RL 3=RR
    p[9] = c.press[w] >> 8; p[10] = c.press[w] & 0xFF; // target pressure = actual
    p[11] = (uint8_t)c.temp[w];                        // target temperature
    p[12] = 0; p[13] = 120;                            // remaining life, months
  }
}

// Answer a ReadDataByIdentifier for a measurement block.
static void answer(uint8_t bus, uint8_t dest, uint16_t did) {
  uint8_t payload[3 + BLOCK_LEN];
  payload[0] = 0x62;
  payload[1] = did >> 8;
  payload[2] = did & 0xFF;
  buildBlock(payload + 3);
  const uint16_t len = sizeof(payload);  // 72

  // First frame: dest | 0x10 len_hi | len_lo | 5 data bytes
  uint8_t ff[8] = {(uint8_t)(0x10 | (len >> 8)), (uint8_t)(len & 0xFF)};
  memcpy(ff + 2, payload, 5);
  if (!sendRaw(bus, dest, ff, 7)) return;

  Frame fc;
  if (!waitFc(200, fc)) return;             // reader never asked us to continue
  if ((fc.data[1] & 0x0F) == 2) return;     // overflow / abort
  uint8_t blockSize = fc.dlc > 2 ? fc.data[2] : 0;
  uint8_t stmin = fc.dlc > 3 ? fc.data[3] : 0;

  uint8_t seq = 1, off = 5, sent = 0;
  while (off < len) {
    uint8_t cf[8] = {(uint8_t)(0x20 | (seq & 0x0F))};
    uint8_t n = min<uint8_t>(6, len - off);
    memcpy(cf + 1, payload + off, n);
    if (!sendRaw(bus, dest, cf, n + 1)) return;
    off += n; seq++; sent++;
    if (blockSize && sent >= blockSize) {   // honour the reader's block size
      sent = 0;
      if (!waitFc(200, fc)) return;
      if ((fc.data[1] & 0x0F) == 2) return;
      blockSize = fc.dlc > 2 ? fc.data[2] : 0;
      stmin = fc.dlc > 3 ? fc.data[3] : 0;
    } else if (off < len) {
      delay(stmin <= 0x7F ? stmin : 1);     // STmin ms (µs codes -> 1 ms)
    }
  }
  s_served++;
}

static void task(void *) {
  Frame f;
  for (;;) {
    if (xQueueReceive(s_rx, &f, portMAX_DELAY) != pdTRUE) continue;
    bool on;
    xSemaphoreTake(s_cfgMx, portMAX_DELAY);
    on = s_cfg.enabled;
    xSemaphoreGive(s_cfgMx);
    if (!on) continue;
    // Single-frame request only: data[1]=length, data[2]=service.
    if ((f.data[1] & 0xF0) != 0x00 || f.dlc < 5) continue;
    if (f.data[2] != 0x22) continue;                      // ReadDataByIdentifier
    uint16_t did = ((uint16_t)f.data[3] << 8) | f.data[4];
    if (did < 0xDCC1 || did > 0xDCCF) continue;           // RDC measurement/status DIDs
    s_lastDid = did;
    s_lastReq = (uint8_t)(f.id - 0x600);                  // requester address
    s_lastBus = f.bus;
    answer(f.bus, s_lastReq, did);
  }
}

void begin() {
  s_cfgMx = xSemaphoreCreateMutex();
  s_rx = xQueueCreate(16, sizeof(Frame));
  canSetRespHook(onRx);
  xTaskCreatePinnedToCore(task, "rdc", 4096, nullptr, 4, nullptr, 1);
}

void configure(bool enabled, const uint16_t pressure_mbar[4], const int8_t temp_c[4]) {
  xSemaphoreTake(s_cfgMx, portMAX_DELAY);
  s_cfg.enabled = enabled;
  for (int i = 0; i < 4; i++) {
    if (pressure_mbar) s_cfg.press[i] = pressure_mbar[i];
    if (temp_c) s_cfg.temp[i] = temp_c[i];
  }
  xSemaphoreGive(s_cfgMx);
}

void statusJson(JsonObject o) {
  Cfg c;
  xSemaphoreTake(s_cfgMx, portMAX_DELAY);
  c = s_cfg;
  xSemaphoreGive(s_cfgMx);
  o["enabled"] = c.enabled;
  JsonArray pr = o["pressure"].to<JsonArray>();   // bar
  JsonArray tp = o["temp"].to<JsonArray>();        // °C
  for (int i = 0; i < 4; i++) { pr.add(c.press[i] / 1000.0); tp.add(c.temp[i]); }
  o["served"] = s_served;
  o["lastDid"] = s_lastDid;
  o["lastReq"] = s_lastReq;
  o["lastBus"] = s_lastBus;
}

}  // namespace rdc
