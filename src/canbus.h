#pragma once
#include "frame.h"
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

enum BusState : uint8_t { BS_OFF = 0, BS_OK, BS_WARN, BS_PASSIVE, BS_BUSOFF, BS_FAIL };

struct BusStats {
  uint32_t rx = 0, tx = 0, txErr = 0, rxDrop = 0;
  uint8_t state = BS_OFF, tec = 0, rec = 0;
  uint32_t bitrate = 0;
  bool listenOnly = false;
  char err[48] = "";
};

// Start both controllers. Returns false if a bus failed (details in stats).
void canInit(uint32_t bitrateA, bool listenA, uint8_t mcpOscMHz,
             uint32_t bitrateB, bool listenB);
bool canSend(Frame &f);                   // f.bus selects channel; fills ts_us
void canPoll();                           // call often (status/recovery)
BusStats canStats(uint8_t bus);
const char *busStateName(uint8_t s);

// Every RX and TX frame is copied here for the sniffer (drop when full).
extern QueueHandle_t g_sniffQ;
extern volatile uint32_t g_sniffDrops;

// Optional RX hook (called from RX tasks) – used by the A<->B self test.
typedef void (*RxHook)(const Frame &);
void canSetRxHook(RxHook h);     // self test
void canSetDiagHook(RxHook h);   // UDS client
void canSetRespHook(RxHook h);   // UDS responder (RDC emulation)
