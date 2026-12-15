// Two CAN channels on the LilyGO T-2CAN-FD:
//   A = MCP2518FD (SPI, ACAN2517FD driver, classic CAN 2.0B mode)
//   B = ESP32-S3 TWAI
#include "canbus.h"
#include "pins.h"
#include <SPI.h>
#include <ACAN2517FD.h>
#include <driver/twai.h>

QueueHandle_t g_sniffQ = nullptr;
volatile uint32_t g_sniffDrops = 0;

static BusStats s_stats[BUS_COUNT];
static portMUX_TYPE s_statMux = portMUX_INITIALIZER_UNLOCKED;
static RxHook s_rxHook = nullptr;
static RxHook s_diagHook = nullptr;
static RxHook s_respHook = nullptr;
static SemaphoreHandle_t s_txLockA = nullptr;

static ACAN2517FD s_mcp(PIN_MCP_CS, SPI, PIN_MCP_INT);
static bool s_mcpUp = false, s_twaiUp = false;

void canSetRxHook(RxHook h) { s_rxHook = h; }
void canSetDiagHook(RxHook h) { s_diagHook = h; }
void canSetRespHook(RxHook h) { s_respHook = h; }

const char *busStateName(uint8_t s) {
  switch (s) {
    case BS_OK: return "ok";
    case BS_WARN: return "warning";
    case BS_PASSIVE: return "error-passive";
    case BS_BUSOFF: return "bus-off";
    case BS_FAIL: return "failed";
    default: return "off";
  }
}

static inline void sniffPush(const Frame &f) {
  if (!g_sniffQ) return;
  if (xQueueSend(g_sniffQ, &f, 0) != pdTRUE) g_sniffDrops++;
}

static void onRx(Frame &f) {
  portENTER_CRITICAL(&s_statMux);
  s_stats[f.bus].rx++;
  portEXIT_CRITICAL(&s_statMux);
  if (s_rxHook) s_rxHook(f);
  if (s_diagHook) s_diagHook(f);
  if (s_respHook) s_respHook(f);
  sniffPush(f);
}

// ---------------------------------------------------------------- bus A (MCP2518FD)
static void mcpRxTask(void *) {
  CANFDMessage m;
  for (;;) {
    bool got = false;
    while (s_mcpUp && s_mcp.receive(m)) {
      got = true;
      Frame f{};
      f.ts_us = micros();
      f.id = m.id;
      f.bus = BUS_A;
      f.dir = DIR_RX;
      f.flags = (m.ext ? FF_EXT : 0) | (m.type == CANFDMessage::CAN_REMOTE ? FF_RTR : 0);
      f.dlc = m.len > 8 ? 8 : m.len;
      memcpy(f.data, m.data, f.dlc);
      onRx(f);
    }
    if (!got) vTaskDelay(1);
  }
}

static void startBusA(uint32_t bitrate, bool listen, uint8_t oscMHz) {
  BusStats &st = s_stats[BUS_A];
  st.bitrate = bitrate;
  st.listenOnly = listen;
  SPI.begin(PIN_SPI_SCK, PIN_SPI_MISO, PIN_SPI_MOSI);
  ACAN2517FDSettings settings(
      oscMHz == 20 ? ACAN2517FDSettings::OSC_20MHz : ACAN2517FDSettings::OSC_40MHz,
      bitrate, DataBitRateFactor::x1);
  settings.mRequestedMode = listen ? ACAN2517FDSettings::ListenOnly : ACAN2517FDSettings::Normal20B;
  settings.mDriverReceiveFIFOSize = 256;
  settings.mDriverTransmitFIFOSize = 32;
  // Classic CAN only: 8-byte payload objects (16 B each) -> deep hardware FIFOs
  settings.mControllerReceiveFIFOPayload = ACAN2517FDSettings::PAYLOAD_8;
  settings.mControllerReceiveFIFOSize = 32;
  settings.mControllerTransmitFIFOPayload = ACAN2517FDSettings::PAYLOAD_8;
  settings.mControllerTransmitFIFOSize = 8;
  settings.mControllerTXQSize = 0;
  const uint32_t err = s_mcp.begin(settings, [] { s_mcp.isr(); });
  if (err) {
    st.state = BS_FAIL;
    snprintf(st.err, sizeof st.err, "MCP2518FD begin 0x%lX", (unsigned long)err);
    Serial.printf("[CAN A] %s\n", st.err);
    return;
  }
  s_mcpUp = true;
  st.state = BS_OK;
  Serial.printf("[CAN A] MCP2518FD up: %lu bit/s, osc %u MHz%s\n", (unsigned long)bitrate,
                oscMHz, listen ? ", listen-only" : "");
}

// ---------------------------------------------------------------- bus B (TWAI)
static bool twaiTiming(uint32_t br, twai_timing_config_t &t) {
  switch (br) {
    case 50000:   t = TWAI_TIMING_CONFIG_50KBITS();  return true;
    case 100000:  t = TWAI_TIMING_CONFIG_100KBITS(); return true;
    case 125000:  t = TWAI_TIMING_CONFIG_125KBITS(); return true;
    case 250000:  t = TWAI_TIMING_CONFIG_250KBITS(); return true;
    case 500000:  t = TWAI_TIMING_CONFIG_500KBITS(); return true;
    case 800000:  t = TWAI_TIMING_CONFIG_800KBITS(); return true;
    case 1000000: t = TWAI_TIMING_CONFIG_1MBITS();   return true;
  }
  return false;
}

static void twaiRxTask(void *) {
  twai_message_t m;
  for (;;) {
    if (!s_twaiUp) { vTaskDelay(10); continue; }
    if (twai_receive(&m, pdMS_TO_TICKS(20)) != ESP_OK) continue;
    Frame f{};
    f.ts_us = micros();
    f.id = m.identifier;
    f.bus = BUS_B;
    f.dir = DIR_RX;
    f.flags = (m.extd ? FF_EXT : 0) | (m.rtr ? FF_RTR : 0);
    f.dlc = m.data_length_code > 8 ? 8 : m.data_length_code;
    memcpy(f.data, m.data, f.dlc);
    onRx(f);
  }
}

static void startBusB(uint32_t bitrate, bool listen) {
  BusStats &st = s_stats[BUS_B];
  st.bitrate = bitrate;
  st.listenOnly = listen;
  twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)PIN_TWAI_TX, (gpio_num_t)PIN_TWAI_RX,
                                                        listen ? TWAI_MODE_LISTEN_ONLY : TWAI_MODE_NORMAL);
  g.rx_queue_len = 256;
  g.tx_queue_len = 32;
  g.alerts_enabled = TWAI_ALERT_BUS_OFF | TWAI_ALERT_BUS_RECOVERED | TWAI_ALERT_RX_QUEUE_FULL |
                     TWAI_ALERT_ERR_PASS | TWAI_ALERT_ABOVE_ERR_WARN | TWAI_ALERT_ERR_ACTIVE;
  twai_timing_config_t t;
  if (!twaiTiming(bitrate, t)) {
    st.state = BS_FAIL;
    snprintf(st.err, sizeof st.err, "unsupported bitrate %lu", (unsigned long)bitrate);
    return;
  }
  twai_filter_config_t fl = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  if (twai_driver_install(&g, &t, &fl) != ESP_OK || twai_start() != ESP_OK) {
    st.state = BS_FAIL;
    snprintf(st.err, sizeof st.err, "TWAI install/start failed");
    return;
  }
  s_twaiUp = true;
  st.state = BS_OK;
  Serial.printf("[CAN B] TWAI up: %lu bit/s%s\n", (unsigned long)bitrate, listen ? ", listen-only" : "");
}

// ---------------------------------------------------------------- public
void canInit(uint32_t bitrateA, bool listenA, uint8_t mcpOscMHz, uint32_t bitrateB, bool listenB) {
  g_sniffQ = xQueueCreate(1024, sizeof(Frame));
  s_txLockA = xSemaphoreCreateMutex();
  startBusA(bitrateA, listenA, mcpOscMHz);
  startBusB(bitrateB, listenB);
  xTaskCreatePinnedToCore(mcpRxTask, "rxA", 4096, nullptr, 12, nullptr, 1);
  xTaskCreatePinnedToCore(twaiRxTask, "rxB", 4096, nullptr, 12, nullptr, 1);
}

bool canSend(Frame &f) {
  if (f.bus >= BUS_COUNT) return false;
  BusStats &st = s_stats[f.bus];
  if (st.listenOnly) return false;
  if (f.dlc > 8) f.dlc = 8;
  bool ok = false;
  if (f.bus == BUS_A) {
    if (!s_mcpUp) return false;
    CANFDMessage m;
    m.id = f.id;
    m.ext = f.flags & FF_EXT;
    m.type = (f.flags & FF_RTR) ? CANFDMessage::CAN_REMOTE : CANFDMessage::CAN_DATA;
    m.len = f.dlc;
    memcpy(m.data, f.data, f.dlc);
    xSemaphoreTake(s_txLockA, portMAX_DELAY);
    ok = s_mcp.tryToSend(m);
    xSemaphoreGive(s_txLockA);
  } else {
    if (!s_twaiUp) return false;
    twai_message_t m{};
    m.identifier = f.id;
    m.extd = (f.flags & FF_EXT) ? 1 : 0;
    m.rtr = (f.flags & FF_RTR) ? 1 : 0;
    m.data_length_code = f.dlc;
    memcpy(m.data, f.data, f.dlc);
    ok = twai_transmit(&m, 0) == ESP_OK;
  }
  f.ts_us = micros();
  f.dir = DIR_TX;
  portENTER_CRITICAL(&s_statMux);
  if (ok) st.tx++; else st.txErr++;
  portEXIT_CRITICAL(&s_statMux);
  if (ok) sniffPush(f);
  return ok;
}

void canPoll() {
  static uint32_t last = 0;
  if (millis() - last < 200) return;
  last = millis();

  if (s_twaiUp) {
    uint32_t alerts = 0;
    twai_read_alerts(&alerts, 0);
    if (alerts & TWAI_ALERT_BUS_OFF) twai_initiate_recovery();
    if (alerts & TWAI_ALERT_BUS_RECOVERED) twai_start();
    twai_status_info_t si;
    if (twai_get_status_info(&si) == ESP_OK) {
      BusStats &st = s_stats[BUS_B];
      st.tec = si.tx_error_counter > 255 ? 255 : si.tx_error_counter;
      st.rec = si.rx_error_counter > 255 ? 255 : si.rx_error_counter;
      st.rxDrop = si.rx_missed_count + si.rx_overrun_count;
      if (si.state == TWAI_STATE_BUS_OFF || si.state == TWAI_STATE_RECOVERING) st.state = BS_BUSOFF;
      else if (si.tx_error_counter >= 128 || si.rx_error_counter >= 128) st.state = BS_PASSIVE;
      else if (si.tx_error_counter >= 96 || si.rx_error_counter >= 96) st.state = BS_WARN;
      else st.state = BS_OK;
    }
  }
  if (s_mcpUp) {
    xSemaphoreTake(s_txLockA, portMAX_DELAY);
    const uint32_t trec = s_mcp.errorCounters();  // CiTREC
    xSemaphoreGive(s_txLockA);
    BusStats &st = s_stats[BUS_A];
    st.rec = trec & 0xFF;
    st.tec = (trec >> 8) & 0xFF;
    if (trec & (1u << 21)) {
      st.state = BS_BUSOFF;
      xSemaphoreTake(s_txLockA, portMAX_DELAY);
      s_mcp.recoverFromRestrictedOperationMode();
      xSemaphoreGive(s_txLockA);
    } else if (trec & ((1u << 20) | (1u << 19))) st.state = BS_PASSIVE;
    else if (trec & ((1u << 18) | (1u << 17) | (1u << 16))) st.state = BS_WARN;
    else st.state = BS_OK;
  }
}

BusStats canStats(uint8_t bus) {
  BusStats s;
  portENTER_CRITICAL(&s_statMux);
  s = s_stats[bus < BUS_COUNT ? bus : 0];
  portEXIT_CRITICAL(&s_statMux);
  return s;
}
