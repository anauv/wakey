#include "idrive.h"
#include "canbus.h"
#include "frame.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace idrive {

static volatile bool s_on = false;
static volatile uint8_t s_bus = BUS_A;

// input state (set from the web panel, consumed by the stream task)
static volatile int16_t s_rot = 0;          // pending rotation delta for the next 0x264
static volatile uint8_t s_btnCat = 0, s_btnSel = 0, s_btnState = 0;
static volatile uint32_t s_sent = 0;

static uint8_t c264 = 0, c267 = 0, cHb = 4;

static void send(uint16_t id, const uint8_t *d, uint8_t len) {
  Frame f{};
  f.id = id;
  f.bus = s_bus;
  f.dir = DIR_TX;
  f.dlc = len;
  memcpy(f.data, d, len);
  canSend(f);
  s_sent++;
}

static void task(void *) {
  TickType_t wake = xTaskGetTickCount();
  uint32_t n = 0;
  for (;;) {
    vTaskDelayUntil(&wake, pdMS_TO_TICKS(50));
    if (!s_on) continue;

    // 0x264 rotary + 0x267 buttons, ~100 ms
    if (n % 2 == 0) {
      int16_t v = 0x8000 + s_rot;
      s_rot = 0;  // one-shot: the delta is the movement since the last frame
      uint8_t d264[6] = {0xE1, 0xFD, c264++, (uint8_t)(v & 0xFF), (uint8_t)(v >> 8), 0x1E};
      send(0x264, d264, 6);

      uint8_t st = s_btnState, cat = s_btnCat, sel = s_btnSel;
      uint8_t d267[6] = {0xE1, 0xFD, c267++, st, (uint8_t)(st ? cat : 0), (uint8_t)(st ? sel : 0)};
      send(0x267, d267, 6);
    }

    // 0x273 / 0x277 heartbeat, ~1 s
    if (n % 20 == 0) {
      uint8_t d273[8] = {0x1D, 0xE1, 0x00, 0xF0, 0xFF, 0x7F, 0xDE, cHb};
      send(0x273, d273, 8);
      uint8_t d277[4] = {0xE1, 0x9D, cHb, 0xFF};
      send(0x277, d277, 4);
      cHb++;
    }
    n++;
  }
}

void begin() {
  xTaskCreatePinnedToCore(task, "idrive", 3072, nullptr, 4, nullptr, 1);
}

void configure(bool enabled, uint8_t bus) {
  s_bus = bus <= BUS_B ? bus : BUS_A;
  s_on = enabled;
}

void rotate(int16_t delta) {
  if (delta > 400) delta = 400;
  if (delta < -400) delta = -400;
  s_rot = delta;
}

void button(uint8_t cat, uint8_t sel, bool down) {
  if (down) { s_btnCat = cat; s_btnSel = sel; s_btnState = 1; }
  else { s_btnState = 0; }  // keep cat/sel; the stream sends an idle 0x267 next
}

void statusJson(JsonObject o) {
  o["enabled"] = (bool)s_on;
  o["bus"] = s_bus;
  o["sent"] = s_sent;
}

}  // namespace idrive
