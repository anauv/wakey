#include "uds.h"
#include "canbus.h"
#include <freertos/queue.h>
#include <vector>

namespace uds {

struct Job {
  uint8_t ecu, bus;          // bus 255 = try A then B
  uint8_t req[6], len;
  bool vin;                  // decode as VIN
  bool scan;                 // part of a scan: no result row when the ECU does not answer
};

struct Result {
  uint8_t ecu, bus;
  String req, resp, text, err;
  bool ok;
};

static const struct { uint8_t addr; const char *name; } kEcus[] = {
    {0x10, "ZGW"}, {0x40, "CAS"}, {0x60, "KOMBI"}, {0x63, "Head unit"}, {0x12, "DME"},
    {0x18, "EGS"}, {0x29, "DSC"}, {0x01, "ACSM"}, {0x72, "FRM"}, {0x00, "JBE"}, {0x35, "TCB/ATM"},
};

static QueueHandle_t s_rx;
static SemaphoreHandle_t s_mx;
static std::vector<Job> s_jobs;
static std::vector<Result> s_results;
static volatile bool s_busy = false;

const char *ecuName(uint8_t a) {
  for (auto &e : kEcus) if (e.addr == a) return e.name;
  return "";
}

static void onRx(const Frame &f) {
  if (f.dir != DIR_RX || f.id < 0x600 || f.id > 0x6FF || f.id == 0x6F1 || f.dlc < 2 || f.data[0] != 0xF1) return;
  xQueueSend(s_rx, &f, 0);
}

static String hex(const uint8_t *d, size_t n) {
  static const char *H = "0123456789ABCDEF";
  String s;
  for (size_t i = 0; i < n; i++) {
    if (i) s += ' ';
    s += H[d[i] >> 4];
    s += H[d[i] & 15];
  }
  return s;
}

static bool sendTo(uint8_t ecu, uint8_t bus, const uint8_t *d, uint8_t n) {
  Frame f{};
  f.id = 0x6F1;
  f.bus = bus;
  f.dlc = n + 1;
  f.data[0] = ecu;
  memcpy(f.data + 1, d, n);
  return canSend(f);
}

// One transaction on one bus. Returns true when the ECU answered (positively or negatively).
static bool transact(const Job &j, uint8_t bus, uint32_t timeoutMs, Result &r) {
  xQueueReset(s_rx);
  uint8_t sf[7] = {j.len};
  memcpy(sf + 1, j.req, j.len);
  if (!sendTo(j.ecu, bus, sf, j.len + 1)) { r.err = "TX failed (listen-only or bus off?)"; return false; }

  std::vector<uint8_t> buf;
  uint16_t total = 0;
  uint8_t seq = 1;
  uint32_t deadline = millis() + timeoutMs;
  Frame f;
  while ((int32_t)(deadline - millis()) > 0) {
    if (xQueueReceive(s_rx, &f, pdMS_TO_TICKS(10)) != pdTRUE) continue;
    if (f.id != 0x600u + j.ecu) continue;
    const uint8_t pci = f.data[1] >> 4;
    if (pci == 0) {                       // single frame
      uint8_t n = min<uint8_t>(f.data[1] & 0x0F, f.dlc - 2);
      buf.assign(f.data + 2, f.data + 2 + n);
      if (n >= 3 && buf[0] == 0x7F && buf[2] == 0x78) {   // response pending
        deadline = millis() + 5000;
        continue;
      }
      break;
    } else if (pci == 1 && f.dlc >= 3) {  // first frame
      total = ((f.data[1] & 0x0F) << 8) | f.data[2];
      buf.assign(f.data + 3, f.data + f.dlc);
      const uint8_t fc[3] = {0x30, 0x00, 0x00};           // continue, no block limit, STmin 0
      sendTo(j.ecu, bus, fc, 3);
      seq = 1;
      deadline = millis() + timeoutMs;
    } else if (pci == 2 && total) {       // consecutive frame
      if ((f.data[1] & 0x0F) != (seq & 0x0F)) { r.err = "ISO-TP sequence error"; break; }
      seq++;
      buf.insert(buf.end(), f.data + 2, f.data + f.dlc);
      if (buf.size() >= total) { buf.resize(total); break; }
      deadline = millis() + timeoutMs;
    }
  }
  if (buf.empty()) { if (r.err.isEmpty()) r.err = "no answer"; return false; }
  r.bus = bus;
  r.resp = hex(buf.data(), buf.size());
  if (buf[0] == 0x7F) {
    char e[48];
    snprintf(e, sizeof e, "negative response, NRC 0x%02X", buf.size() > 2 ? buf[2] : 0);
    r.err = e;
    r.ok = false;
    return true;
  }
  r.ok = true;
  r.err = "";
  size_t start = j.vin ? 3 : 0;          // skip 62 F1 90
  for (size_t i = start; i < buf.size(); i++)
    if (buf[i] >= 0x20 && buf[i] < 0x7F) r.text += (char)buf[i];
  return true;
}

static void task(void *) {
  for (;;) {
    Job j;
    bool have = false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (!s_jobs.empty()) { j = s_jobs.front(); s_jobs.erase(s_jobs.begin()); have = true; }
    s_busy = have || !s_jobs.empty();
    xSemaphoreGive(s_mx);
    if (!have) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }

    Result r{};
    r.ecu = j.ecu;
    r.bus = j.bus;
    r.req = hex(j.req, j.len);
    const uint32_t to = j.scan ? 300 : 1000;
    bool answered = false;
    if (j.bus == 255) {
      for (uint8_t b = 0; b < BUS_COUNT && !answered; b++) { r.err = ""; answered = transact(j, b, to, r); }
      if (!answered) r.bus = 255;
    } else {
      answered = transact(j, j.bus, to, r);
    }
    if (answered || !j.scan) {
      xSemaphoreTake(s_mx, portMAX_DELAY);
      s_results.push_back(r);
      if (s_results.size() > 24) s_results.erase(s_results.begin());
      xSemaphoreGive(s_mx);
    }
  }
}

void begin() {
  s_rx = xQueueCreate(32, sizeof(Frame));
  s_mx = xSemaphoreCreateMutex();
  canSetDiagHook(onRx);
  xTaskCreatePinnedToCore(task, "uds", 4096, nullptr, 4, nullptr, 1);
}

bool request(uint8_t ecu, uint8_t bus, const uint8_t *payload, uint8_t len, String &err) {
  if (len == 0 || len > 6) { err = "request must be 1..6 bytes"; return false; }
  Job j{};
  j.ecu = ecu;
  j.bus = bus;
  memcpy(j.req, payload, len);
  j.len = len;
  j.vin = len == 3 && payload[0] == 0x22 && payload[1] == 0xF1 && payload[2] == 0x90;
  xSemaphoreTake(s_mx, portMAX_DELAY);
  if (s_jobs.size() > 32) { xSemaphoreGive(s_mx); err = "busy"; return false; }
  s_jobs.push_back(j);
  s_busy = true;
  xSemaphoreGive(s_mx);
  return true;
}

bool scanVin(String &err) {
  for (auto &e : kEcus) {
    Job j{};
    j.ecu = e.addr;
    j.bus = 255;
    j.req[0] = 0x22; j.req[1] = 0xF1; j.req[2] = 0x90;
    j.len = 3;
    j.vin = true;
    j.scan = true;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_jobs.push_back(j);
    s_busy = true;
    xSemaphoreGive(s_mx);
  }
  return true;
}

void clear() {
  xSemaphoreTake(s_mx, portMAX_DELAY);
  s_results.clear();
  xSemaphoreGive(s_mx);
}

void statusJson(JsonObject o) {
  xSemaphoreTake(s_mx, portMAX_DELAY);
  o["busy"] = (bool)s_busy;
  o["pending"] = s_jobs.size();
  JsonArray a = o["results"].to<JsonArray>();
  for (const Result &r : s_results) {
    JsonObject x = a.add<JsonObject>();
    x["ecu"] = r.ecu;
    x["name"] = ecuName(r.ecu);
    x["bus"] = r.bus;
    x["req"] = r.req;
    x["resp"] = r.resp;
    x["text"] = r.text;
    x["ok"] = r.ok;
    x["err"] = r.err;
  }
  xSemaphoreGive(s_mx);
}

}  // namespace uds
