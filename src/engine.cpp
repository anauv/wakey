#include "engine.h"
#include "canbus.h"
#include "settings.h"
#include <LittleFS.h>
#include <sys/time.h>
#include <math.h>

namespace engine {

// =================================================================== model
enum FieldType : uint8_t { F_COUNTER, F_SIGNAL, F_MAP, F_FLAG, F_ACCUM, F_CRC8, F_SUM };
enum SrcType : uint8_t { S_CTL, S_HOUR, S_MINUTE, S_SECOND, S_DAY, S_MONTH, S_YEAR, S_UPTIME, S_CONST };

struct Field {
  FieldType type = F_SIGNAL;
  SrcType src = S_CTL;
  int16_t ctl = -1;          // control index
  uint16_t start = 0;        // Intel bit index (bit 0 = LSB of byte 0)
  uint8_t len = 8;
  bool bigEndian = false, isSigned = false;
  double scale = 1, offset = 0, constant = 0;
  // counter
  int32_t cmin = 0, cmax = 14, step = 1, cur = 0;
  // gating: if terminal index < minTerm -> write fallback
  int8_t minTerm = -1;
  int32_t fallback = 0;
  // flag
  int32_t onVal = 1, offVal = 0;
  uint16_t blinkMs = 0;
  // map
  std::vector<int32_t> values;
  // accumulator
  double acc = 0;
  uint32_t lastMs = 0;
  // checksum
  uint8_t byteIdx = 0, from = 1, to = 7;
  uint8_t poly = 0x1D, init = 0xFF, xorOut = 0xFF;
  int32_t add = 0;
  bool addId = false;
  std::vector<uint8_t> pre, post;
};

struct Msg {
  String name, note;
  uint32_t id = 0;
  bool ext = false;
  uint8_t bus = BUS_A;
  uint16_t period = 100;
  uint8_t dlc = 8;
  uint8_t tmpl[8] = {0};
  uint8_t last[8] = {0};
  uint32_t activeMask = 0xFFFFFFFF;  // bit per terminal state index
  bool enabled = true;
  // event frames ("event": true): sent when the bus wakes (at +0 s, +2 s, +10 s),
  // whenever their content changes, on request, and every `period` ms if period > 0
  bool event = false, forceSend = false, hasSent = false;
  uint8_t burst = 3;
  uint32_t wakeAt = 0;
  uint8_t lastSent[8] = {0};
  uint32_t next = 0, txCount = 0;
  std::vector<Field> fields;
};

struct Control {
  String key, label, type, unit, group;
  std::vector<String> options;
  float min = 0, max = 1, step = 1, def = 0, val = 0;
};

struct Periodic {
  Frame f;
  uint32_t period, next;
};

struct Output {
  uint8_t gpio;
  String name;
  uint32_t mask;      // ignition states (bit per option) where the output is on
  bool activeLow;
  bool on;
};

// GPIOs that are free on the T-2CAN-FD header and not strapping/CAN/SPI pins
static bool outputPinAllowed(int g) {
  static const int ok[] = {4, 5, 14, 15, 16, 17, 18, 21, 38, 39, 40, 41, 42};
  for (int p : ok) if (p == g) return true;
  return false;
}

struct Profile {
  String name, title, description;
  uint32_t bitrate[2] = {0, 0};   // recommended bus bitrates (0 = no hint)
  std::vector<Output> outputs;
  std::vector<Control> controls;
  std::vector<Msg> msgs;
  int termCtl = -1;
  int startIdx = -1, runIdx = -1;
  uint32_t crankMs = 1200, sleepAfterS = 0;
};

static Profile P;
static std::vector<Periodic> s_periodic;
static SemaphoreHandle_t s_mx;
static volatile bool s_sim = false;
static uint32_t s_rev = 1;
static uint32_t s_crankUntil = 0, s_offSince = 0;
static int s_tz = 0;

struct Lock {
  Lock() { xSemaphoreTakeRecursive(s_mx, portMAX_DELAY); }
  ~Lock() { xSemaphoreGiveRecursive(s_mx); }
};

// =================================================================== helpers
static int64_t num(JsonVariantConst v, int64_t def) {
  if (v.isNull()) return def;
  if (v.is<const char *>()) return strtoll(v.as<const char *>(), nullptr, 0);
  if (v.is<bool>()) return v.as<bool>() ? 1 : 0;
  return v.as<int64_t>();
}
static double numf(JsonVariantConst v, double def) {
  if (v.isNull()) return def;
  if (v.is<const char *>()) {
    const char *s = v.as<const char *>();
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) return (double)strtoll(s, nullptr, 0);
    return atof(s);
  }
  return v.as<double>();
}
static std::vector<uint8_t> byteList(JsonVariantConst v) {
  std::vector<uint8_t> out;
  if (v.is<const char *>()) {
    uint8_t b[16];
    int n = parseHexBytes(v.as<const char *>(), b, 16);
    out.assign(b, b + n);
  } else if (v.is<JsonArrayConst>()) {
    for (JsonVariantConst e : v.as<JsonArrayConst>()) out.push_back((uint8_t)num(e, 0));
  }
  return out;
}

static int findControl(const Profile &p, const char *key) {
  if (!key) return -1;
  for (size_t i = 0; i < p.controls.size(); i++)
    if (p.controls[i].key == key) return (int)i;
  return -1;
}
static int findOption(const Control &c, const String &name) {
  for (size_t i = 0; i < c.options.size(); i++)
    if (c.options[i].equalsIgnoreCase(name)) return (int)i;
  return -1;
}
static int termIndex() {
  return P.termCtl >= 0 ? (int)P.controls[P.termCtl].val : 0;
}

static void putBits(uint8_t *buf, uint16_t start, uint8_t len, uint64_t raw, bool be) {
  if (be && (start % 8) == 0 && (len % 8) == 0) {
    int nb = len / 8;
    for (int i = 0; i < nb; i++) {
      int idx = start / 8 + i;
      if (idx < 8) buf[idx] = (raw >> (8 * (nb - 1 - i))) & 0xFF;
    }
    return;
  }
  for (uint8_t i = 0; i < len; i++) {
    uint16_t bit = start + i;
    if (bit >= 64) break;
    uint8_t &b = buf[bit / 8];
    if ((raw >> i) & 1) b |= (1 << (bit % 8));
    else b &= ~(1 << (bit % 8));
  }
}

static uint64_t clampRaw(double v, uint8_t len, bool isSigned) {
  int64_t r = llround(v);
  if (isSigned) {
    int64_t lo = -(1LL << (len - 1)), hi = (1LL << (len - 1)) - 1;
    r = r < lo ? lo : (r > hi ? hi : r);
    return (uint64_t)r & (len >= 64 ? ~0ULL : ((1ULL << len) - 1));
  }
  uint64_t hi = len >= 64 ? ~0ULL : ((1ULL << len) - 1);
  if (r < 0) return 0;
  return (uint64_t)r > hi ? hi : (uint64_t)r;
}

static uint8_t crc8(const uint8_t *d, size_t n, uint8_t poly, uint8_t crc) {
  for (size_t i = 0; i < n; i++) {
    crc ^= d[i];
    for (int b = 0; b < 8; b++) crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ poly) : (uint8_t)(crc << 1);
  }
  return crc;
}

static double sourceValue(const Field &f) {
  if (f.src == S_CTL) return f.ctl >= 0 ? P.controls[f.ctl].val : 0;
  if (f.src == S_CONST) return f.constant;
  if (f.src == S_UPTIME) return millis() / 1000.0;
  time_t now = time(nullptr) + s_tz * 60;
  struct tm t;
  gmtime_r(&now, &t);
  switch (f.src) {
    case S_HOUR: return t.tm_hour;
    case S_MINUTE: return t.tm_min;
    case S_SECOND: return t.tm_sec;
    case S_DAY: return t.tm_mday;
    case S_MONTH: return t.tm_mon + 1;
    case S_YEAR: return t.tm_year + 1900;
    default: return 0;
  }
}

// =================================================================== frame build
static void buildFrame(Msg &m, uint8_t *out) {
  memcpy(out, m.tmpl, 8);
  const int term = termIndex();
  const uint32_t now = millis();
  // pass 1: counters + values, pass 2: checksums
  for (int pass = 0; pass < 2; pass++) {
    for (Field &f : m.fields) {
      const bool isSum = f.type == F_CRC8 || f.type == F_SUM;
      if ((pass == 0) == isSum) continue;
      const bool gated = f.minTerm >= 0 && term < f.minTerm;
      switch (f.type) {
        case F_COUNTER:
          putBits(out, f.start, f.len, (uint64_t)f.cur, false);
          f.cur += f.step;
          if (f.cur > f.cmax) f.cur = f.cmin;
          break;
        case F_SIGNAL: {
          if (gated) { putBits(out, f.start, f.len, (uint64_t)f.fallback, f.bigEndian); break; }
          const double raw = (sourceValue(f) - f.offset) / (f.scale == 0 ? 1 : f.scale);
          putBits(out, f.start, f.len, clampRaw(raw, f.len, f.isSigned), f.bigEndian);
          break;
        }
        case F_MAP: {
          int idx = (int)lround(sourceValue(f));
          int32_t v = f.fallback;
          if (!gated && !f.values.empty()) {
            if (idx < 0) idx = 0;
            if (idx >= (int)f.values.size()) idx = f.values.size() - 1;
            v = f.values[idx];
          }
          putBits(out, f.start, f.len, (uint64_t)(uint32_t)v, f.bigEndian);
          break;
        }
        case F_FLAG: {
          bool on = !gated && sourceValue(f) != 0;
          if (on && f.blinkMs) on = (now % f.blinkMs) < f.blinkMs / 2;
          putBits(out, f.start, f.len, (uint64_t)(uint32_t)(on ? f.onVal : f.offVal), f.bigEndian);
          break;
        }
        case F_ACCUM: {
          const uint32_t dt = f.lastMs ? now - f.lastMs : 0;
          f.lastMs = now;
          if (!gated) f.acc += sourceValue(f) * f.scale * dt / 1000.0;
          const double mod = ldexp(1.0, f.len);
          f.acc = fmod(f.acc, mod);
          putBits(out, f.start, f.len, (uint64_t)f.acc, f.bigEndian);
          break;
        }
        case F_CRC8: {
          uint8_t c = f.init;
          if (!f.pre.empty()) c = crc8(f.pre.data(), f.pre.size(), f.poly, c);
          if (f.to >= f.from && f.to < 8) c = crc8(out + f.from, f.to - f.from + 1, f.poly, c);
          if (!f.post.empty()) c = crc8(f.post.data(), f.post.size(), f.poly, c);
          out[f.byteIdx & 7] = c ^ f.xorOut;
          break;
        }
        case F_SUM: {
          uint32_t s = f.add;
          for (int i = f.from; i <= f.to && i < 8; i++) s += out[i];
          if (f.addId) s += (m.id & 0xFF) + ((m.id >> 8) & 0xFF);
          out[f.byteIdx & 7] = (uint8_t)(s & 0xFF) ^ f.xorOut;
          break;
        }
      }
    }
  }
}

// =================================================================== profile parse
static bool parseBits(JsonObjectConst o, Field &f, String &err) {
  if (!o["byte"].isNull()) {
    f.start = num(o["byte"], 0) * 8;
    f.len = num(o["len"], 8);
  } else {
    f.start = num(o["start"], 0);
    f.len = num(o["len"], 8);
  }
  f.bigEndian = String(o["endian"] | "little") == "big";
  if (f.len == 0 || f.len > 64 || f.start + f.len > 64) { err = "bit range outside 8 bytes"; return false; }
  return true;
}

static bool parseSource(JsonObjectConst o, const Profile &p, Field &f, String &err) {
  const char *src = o["src"] | (const char *)nullptr;
  if (!src) src = o["ctl"] | (const char *)nullptr;
  if (!src) {
    if (!o["value"].isNull()) { f.src = S_CONST; f.constant = numf(o["value"], 0); return true; }
    err = "field needs \"ctl\""; return false;
  }
  String s(src);
  if (s == "$hour") f.src = S_HOUR;
  else if (s == "$minute") f.src = S_MINUTE;
  else if (s == "$second") f.src = S_SECOND;
  else if (s == "$day") f.src = S_DAY;
  else if (s == "$month") f.src = S_MONTH;
  else if (s == "$year") f.src = S_YEAR;
  else if (s == "$uptime") f.src = S_UPTIME;
  else {
    f.src = S_CTL;
    f.ctl = findControl(p, src);
    if (f.ctl < 0) { err = "unknown control '" + s + "'"; return false; }
  }
  return true;
}

static bool parseProfile(const char *json, size_t len, Profile &p, String &err) {
  JsonDocument doc;
  DeserializationError e = deserializeJson(doc, json, len);
  if (e) { err = String("JSON: ") + e.c_str(); return false; }
  JsonObjectConst root = doc.as<JsonObjectConst>();
  p.title = root["name"] | "Unnamed profile";
  p.description = root["description"] | "";

  for (JsonObjectConst c : root["controls"].as<JsonArrayConst>()) {
    Control ctl;
    ctl.key = c["key"] | "";
    if (ctl.key.isEmpty()) { err = "control without key"; return false; }
    ctl.label = c["label"] | ctl.key.c_str();
    ctl.type = c["type"] | "slider";
    ctl.unit = c["unit"] | "";
    ctl.group = c["group"] | "";
    for (JsonVariantConst o : c["options"].as<JsonArrayConst>()) ctl.options.push_back(o.as<const char *>());
    if (ctl.type == "select") {
      if (ctl.options.empty()) { err = "select '" + ctl.key + "' has no options"; return false; }
      ctl.min = 0;
      ctl.max = ctl.options.size() - 1;
      ctl.step = 1;
      ctl.def = c["default"].is<const char *>() ? max(0, findOption(ctl, c["default"].as<const char *>()))
                                                 : numf(c["default"], 0);
    } else if (ctl.type == "toggle") {
      ctl.min = 0; ctl.max = 1; ctl.step = 1;
      ctl.def = numf(c["default"], 0);
    } else {
      ctl.min = numf(c["min"], 0);
      ctl.max = numf(c["max"], 100);
      ctl.step = numf(c["step"], 1);
      ctl.def = numf(c["default"], ctl.min);
    }
    ctl.val = ctl.def;
    p.controls.push_back(ctl);
  }

  JsonObjectConst ign = root["ignition"];
  p.termCtl = findControl(p, ign["control"] | "terminal");
  if (p.termCtl >= 0) {
    const Control &tc = p.controls[p.termCtl];
    p.startIdx = findOption(tc, ign["start"] | "start");
    p.runIdx = findOption(tc, ign["run"] | "running");
  }
  p.crankMs = num(ign["crank_ms"], 1200);
  p.sleepAfterS = num(ign["sleep_after_s"], 0);

  JsonArrayConst br = root["bitrate"];
  for (int b = 0; b < 2 && b < (int)br.size(); b++) p.bitrate[b] = num(br[b], 0);

  for (JsonObjectConst oo : root["outputs"].as<JsonArrayConst>()) {
    Output o;
    o.gpio = num(oo["gpio"], 255);
    if (!outputPinAllowed(o.gpio)) { err = "output gpio " + String(o.gpio) + " not allowed"; return false; }
    o.name = oo["name"] | "output";
    o.activeLow = oo["active_low"] | false;
    o.on = false;
    o.mask = 0;
    if (p.termCtl < 0) { err = "outputs need an ignition control"; return false; }
    for (JsonVariantConst a : oo["on"].as<JsonArrayConst>()) {
      int i = findOption(p.controls[p.termCtl], a.as<const char *>());
      if (i < 0) { err = "output '" + o.name + "': unknown ignition state"; return false; }
      o.mask |= 1u << i;
    }
    p.outputs.push_back(o);
  }

  for (JsonObjectConst mo : root["messages"].as<JsonArrayConst>()) {
    Msg m;
    m.name = mo["name"] | "";
    m.note = mo["note"] | "";
    m.id = num(mo["id"], 0);
    m.ext = mo["ext"] | (m.id > 0x7FF);
    String bus = mo["bus"] | "A";
    m.bus = (bus == "B" || bus == "b" || bus == "1") ? BUS_B : BUS_A;
    m.event = mo["event"] | false;
    m.period = num(mo["period"], m.event ? 0 : 100);
    if (!m.event && m.period < 5) m.period = 5;
    if (m.event && m.period && m.period < 100) m.period = 100;
    std::vector<uint8_t> d = byteList(mo["data"]);
    m.dlc = num(mo["dlc"], d.empty() ? 8 : d.size());
    if (m.dlc > 8) m.dlc = 8;
    memcpy(m.tmpl, d.data(), min((size_t)8, d.size()));
    m.enabled = mo["enabled"] | true;
    if (mo["active"].is<JsonArrayConst>() && p.termCtl >= 0) {
      m.activeMask = 0;
      for (JsonVariantConst a : mo["active"].as<JsonArrayConst>()) {
        int i = findOption(p.controls[p.termCtl], a.as<const char *>());
        if (i < 0) { err = m.name + ": unknown ignition state in active[]"; return false; }
        m.activeMask |= 1u << i;
      }
    }
    for (JsonObjectConst fo : mo["fields"].as<JsonArrayConst>()) {
      Field f;
      String t = fo["type"] | "signal";
      String ferr;
      if (t == "counter") {
        f.type = F_COUNTER;
        if (!parseBits(fo, f, ferr)) { err = m.name + ": " + ferr; return false; }
        f.cmin = num(fo["min"], 0);
        f.cmax = num(fo["max"], (1 << min<int>(f.len, 16)) - 1);
        f.step = num(fo["step"], 1);
        f.cur = f.cmin;
      } else if (t == "signal" || t == "map" || t == "flag" || t == "accum") {
        f.type = t == "signal" ? F_SIGNAL : t == "map" ? F_MAP : t == "flag" ? F_FLAG : F_ACCUM;
        if (!parseBits(fo, f, ferr) || !parseSource(fo, p, f, ferr)) { err = m.name + ": " + ferr; return false; }
        f.scale = numf(fo["scale"], 1);
        f.offset = numf(fo["offset"], 0);
        f.isSigned = fo["signed"] | false;
        f.onVal = num(fo["on"], (1 << min<int>(f.len, 30)) - 1);
        if (f.len == 1) f.onVal = num(fo["on"], 1);
        f.offVal = num(fo["off"], 0);
        f.blinkMs = num(fo["blink_ms"], 0);
        f.fallback = num(fo["fallback"], 0);
        if (fo["values"].is<JsonArrayConst>())
          for (JsonVariantConst v : fo["values"].as<JsonArrayConst>()) f.values.push_back((int32_t)num(v, 0));
        if (f.type == F_MAP && f.values.empty()) { err = m.name + ": map without values"; return false; }
      } else if (t == "crc8" || t == "sum") {
        f.type = t == "crc8" ? F_CRC8 : F_SUM;
        f.byteIdx = num(fo["byte"], 0);
        f.from = num(fo["from"], 1);
        f.to = num(fo["to"], m.dlc - 1);
        f.poly = num(fo["poly"], 0x1D);
        f.init = num(fo["init"], f.type == F_CRC8 ? 0xFF : 0);
        f.xorOut = num(fo["xor"], f.type == F_CRC8 ? 0xFF : 0);
        f.add = num(fo["add"], 0);
        f.addId = fo["add_id"] | false;
        f.pre = byteList(fo["pre"]);
        f.post = byteList(fo["post"]);
      } else {
        err = m.name + ": unknown field type '" + t + "'";
        return false;
      }
      // optional gating on ignition state
      if (fo["min_ignition"].is<const char *>() && p.termCtl >= 0) {
        f.minTerm = findOption(p.controls[p.termCtl], fo["min_ignition"].as<const char *>());
        if (f.minTerm < 0) { err = m.name + ": unknown min_ignition"; return false; }
      }
      m.fields.push_back(f);
    }
    p.msgs.push_back(m);
  }
  if (p.msgs.size() > 128) { err = "too many messages (max 128)"; return false; }
  return true;
}

static bool readFile(const String &path, String &out) {
  File f = LittleFS.open(path, "r");
  if (!f) return false;
  out = f.readString();
  return true;
}

bool validateProfile(const char *json, size_t len, String &err) {
  Profile tmp;
  return parseProfile(json, len, tmp, err);
}

bool loadProfile(const String &name, String &err) {
  String json;
  if (!readFile("/profiles/" + name + ".json", json)) { err = "profile not found: " + name; return false; }
  Profile tmp;
  if (!parseProfile(json.c_str(), json.length(), tmp, err)) return false;
  tmp.name = name;
  Lock l;
  for (const Output &o : P.outputs) pinMode(o.gpio, INPUT);
  P = std::move(tmp);
  for (Output &o : P.outputs) {
    digitalWrite(o.gpio, o.activeLow ? HIGH : LOW);
    pinMode(o.gpio, OUTPUT);
  }
  const uint32_t now = millis();
  for (size_t i = 0; i < P.msgs.size(); i++) P.msgs[i].next = now + (i * 7) % max<uint16_t>(P.msgs[i].period, 1);
  s_crankUntil = 0;
  s_offSince = now;
  s_rev++;
  return true;
}

String profileName() { Lock l; return P.name; }
uint32_t profileRev() { return s_rev; }

// =================================================================== controls
void setSim(bool on) {
  Lock l;
  if (on && !s_sim) {
    const uint32_t now = millis();
    s_offSince = now;
    for (size_t i = 0; i < P.msgs.size(); i++) P.msgs[i].next = now + (i * 7) % max<uint16_t>(P.msgs[i].period, 1);
  }
  s_sim = on;
}
bool simOn() { return s_sim; }

static void applyTerminal(int idx) {
  Control &tc = P.controls[P.termCtl];
  const int prev = (int)tc.val;
  tc.val = idx;
  const uint32_t now = millis();
  if (idx == 0 && prev != 0) s_offSince = now;
  s_crankUntil = (idx == P.startIdx && P.runIdx >= 0 && P.crankMs) ? now + P.crankMs : 0;
}

bool setIgnition(const String &state, String &err) {
  Lock l;
  if (P.termCtl < 0) { err = "profile has no ignition control"; return false; }
  int idx = findOption(P.controls[P.termCtl], state);
  if (idx < 0) { err = "unknown ignition state"; return false; }
  applyTerminal(idx);
  return true;
}

bool setControl(const String &key, JsonVariantConst value, String &err) {
  Lock l;
  int i = findControl(P, key.c_str());
  if (i < 0) { err = "unknown control"; return false; }
  Control &c = P.controls[i];
  float v;
  if (value.is<const char *>() && c.type == "select") {
    int o = findOption(c, value.as<const char *>());
    if (o < 0) { err = "unknown option"; return false; }
    v = o;
  } else {
    v = numf(value, c.val);
  }
  if (v < c.min) v = c.min;
  if (v > c.max) v = c.max;
  if (i == P.termCtl) applyTerminal((int)v);
  else c.val = v;
  return true;
}

bool setMessage(int index, int enabled, int bus) {
  Lock l;
  if (index < 0 || index >= (int)P.msgs.size()) return false;
  if (enabled >= 0) P.msgs[index].enabled = enabled;
  if (bus == BUS_A || bus == BUS_B) P.msgs[index].bus = bus;
  return true;
}

bool sendMessageNow(int index) {
  Lock l;
  if (index < 0 || index >= (int)P.msgs.size()) return false;
  P.msgs[index].forceSend = true;
  return true;
}

bool sendOnce(Frame f) { return canSend(f); }

int addPeriodic(const Frame &f, uint32_t periodMs) {
  Lock l;
  if (s_periodic.size() >= 32) return -1;
  s_periodic.push_back({f, max<uint32_t>(periodMs, 5), millis()});
  return s_periodic.size() - 1;
}
bool removePeriodic(int index) {
  Lock l;
  if (index < 0 || index >= (int)s_periodic.size()) return false;
  s_periodic.erase(s_periodic.begin() + index);
  return true;
}

void setClock(uint32_t epoch, int tzMinutes) {
  struct timeval tv = {(time_t)epoch, 0};
  settimeofday(&tv, nullptr);
  s_tz = tzMinutes;
}

// =================================================================== drive simulator
struct DriveSim {
  bool on = false;
  uint32_t lastStep = 0, dwellUntil = 0;
  float target = 50;
  int iSpeed = -1, iRpm = -1, iThrottle = -1, iSteer = -1, iGear = -1, gearD = -1;
} s_drive;

static void setCtlVal(int idx, float v) {
  if (idx < 0) return;
  Control &c = P.controls[idx];
  if (v < c.min) v = c.min;
  if (v > c.max) v = c.max;
  c.val = v;
}
static float ctlVal(int idx) { return idx < 0 ? 0.0f : P.controls[idx].val; }

void setDrive(bool on) {
  Lock l;
  s_drive.on = on;
  if (on) {
    s_drive.iSpeed = findControl(P, "speed");
    s_drive.iRpm = findControl(P, "rpm");
    s_drive.iThrottle = findControl(P, "throttle");
    s_drive.iSteer = findControl(P, "steering");
    s_drive.iGear = findControl(P, "gear");
    s_drive.gearD = s_drive.iGear >= 0 ? findOption(P.controls[s_drive.iGear], "D") : -1;
    s_drive.lastStep = millis();
    s_drive.dwellUntil = 0;
    s_drive.target = 50;
  }
}
bool driveOn() { return s_drive.on; }

// Nudge the driving controls toward a plausible journey. Called from the
// scheduler (already holding Lock) while the bus is awake.
static void driveStep(uint32_t now) {
  if (now - s_drive.lastStep < 100) return;
  float dt = (now - s_drive.lastStep) / 1000.0f;
  if (dt > 0.5f) dt = 0.1f;
  s_drive.lastStep = now;

  float speed = ctlVal(s_drive.iSpeed);
  // pick a new cruise target once settled and the dwell has elapsed
  if ((int32_t)(now - s_drive.dwellUntil) >= 0 && fabsf(speed - s_drive.target) < 4) {
    static const float opts[] = {0, 30, 50, 70, 90, 120, 50, 80};
    s_drive.target = opts[random(0, sizeof(opts) / sizeof(opts[0]))];
    s_drive.dwellUntil = now + random(4000, 12000);
  }

  float accel;  // km/h per second
  if (speed < s_drive.target - 1) accel = 16;
  else if (speed > s_drive.target + 1) accel = -28;
  else accel = 0;
  speed += accel * dt;
  if (speed < 0) speed = 0;
  setCtlVal(s_drive.iSpeed, speed);

  float thr;  // %
  if (accel > 0) thr = 25 + (s_drive.target - speed) * 1.5f;
  else if (accel < 0) thr = 0;
  else thr = 12 + speed * 0.08f;
  if (thr < 0) thr = 0;
  if (thr > 95) thr = 95;
  setCtlVal(s_drive.iThrottle, thr);

  float rpm = (speed > 0.5f || thr > 4) ? 850 + speed * 13 + thr * 9 : 800;
  setCtlVal(s_drive.iRpm, rpm);

  float steer = 42 * sinf(now * 0.0006f) + 16 * sinf(now * 0.00017f);
  setCtlVal(s_drive.iSteer, steer);

  if (s_drive.gearD >= 0 && speed > 2) setCtlVal(s_drive.iGear, s_drive.gearD);
}

// =================================================================== scheduler
static bool s_sleeping = false;
static bool s_awake = false;
static const uint32_t kWakeBurst[3] = {0, 2000, 10000};  // event frames after the bus wakes

static void schedTask(void *) {
  TickType_t wake = xTaskGetTickCount();
  Frame out[24];
  for (;;) {
    vTaskDelayUntil(&wake, 1);
    int n = 0;
    {
      Lock l;
      const uint32_t now = millis();
      if (s_crankUntil && (int32_t)(now - s_crankUntil) >= 0) {
        P.controls[P.termCtl].val = P.runIdx;
        s_crankUntil = 0;
      }
      const int term = termIndex();
      s_sleeping = P.sleepAfterS && term == 0 && (now - s_offSince) > P.sleepAfterS * 1000UL;
      for (Output &o : P.outputs) {
        const bool on = s_sim && ((o.mask >> term) & 1);
        if (on != o.on) {
          o.on = on;
          digitalWrite(o.gpio, on != o.activeLow ? HIGH : LOW);
        }
      }
      const bool awake = s_sim && !s_sleeping;
      if (awake && !s_awake)
        for (Msg &m : P.msgs)
          if (m.event) { m.wakeAt = now; m.burst = 0; }
      s_awake = awake;
      if (awake) {
        if (s_drive.on) driveStep(now);
        for (Msg &m : P.msgs) {
          if (n >= 20) break;
          if (!m.enabled || !((m.activeMask >> term) & 1)) continue;
          if (m.event) {
            uint8_t data[8];
            buildFrame(m, data);
            bool due = m.forceSend || (m.hasSent && memcmp(data, m.lastSent, 8) != 0);
            if (m.burst < 3 && (int32_t)(now - m.wakeAt) >= (int32_t)kWakeBurst[m.burst]) { due = true; m.burst++; }
            if (m.period && (int32_t)(now - m.next) >= 0) { due = true; m.next = now + m.period; }
            memcpy(m.last, data, 8);
            if (!due) continue;
            m.forceSend = false;
            m.hasSent = true;
            memcpy(m.lastSent, data, 8);
            Frame &f = out[n++];
            memset(&f, 0, sizeof f);
            f.id = m.id;
            f.bus = m.bus;
            f.dlc = m.dlc;
            f.flags = m.ext ? FF_EXT : 0;
            memcpy(f.data, data, 8);
            m.txCount++;
            continue;
          }
          if ((int32_t)(now - m.next) < 0) continue;
          m.next += m.period;
          if ((int32_t)(now - m.next) > 0) m.next = now + m.period;  // fell behind
          Frame &f = out[n++];
          memset(&f, 0, sizeof f);
          f.id = m.id;
          f.bus = m.bus;
          f.dlc = m.dlc;
          f.flags = m.ext ? FF_EXT : 0;
          buildFrame(m, f.data);
          memcpy(m.last, f.data, 8);
          m.txCount++;
        }
      }
      for (Periodic &p : s_periodic) {
        if (n >= 24) break;
        if ((int32_t)(now - p.next) < 0) continue;
        p.next = now + p.period;
        out[n++] = p.f;
      }
    }
    for (int i = 0; i < n; i++) canSend(out[i]);
    canPoll();
  }
}

// =================================================================== replay (candump .log)
struct Replay {
  volatile bool active = false, stop = false;
  String path, err;
  uint8_t mode = 0;  // 0 auto by interface name, 1 all->A, 2 all->B
  bool loop = false, skipSim = true;
  float speed = 1;
  uint32_t sent = 0, size = 0, pos = 0;
};
static Replay R;

static int8_t ifaceToBus(const char *iface) {
  String s(iface);
  s.toLowerCase();
  String a = g_settings.busName[0], b = g_settings.busName[1];
  a.toLowerCase(); b.toLowerCase();
  if (s == a || s == "a" || s == "can0" || s == "vcan0" || s == "kcan" || s == "k-can") return BUS_A;
  if (s == b || s == "b" || s == "can1" || s == "vcan1" || s == "ptcan" || s == "pt-can") return BUS_B;
  return BUS_A;
}

static bool simOwnsId(uint32_t id, uint8_t bus) {
  Lock l;
  if (!s_sim) return false;
  for (const Msg &m : P.msgs)
    if (m.enabled && m.id == id && m.bus == bus) return true;
  return false;
}

static void replayTask(void *) {
  File f = LittleFS.open(R.path, "r");
  if (!f) { R.err = "cannot open file"; R.active = false; vTaskDelete(nullptr); return; }
  R.size = f.size();
  char line[200];
  double t0 = -1;
  uint64_t start = 0;
  while (!R.stop) {
    if (!f.available()) {
      if (!R.loop) break;
      f.seek(0);
      t0 = -1;
      continue;
    }
    size_t n = f.readBytesUntil('\n', line, sizeof line - 1);
    line[n] = 0;
    R.pos = f.position();
    // (1700000000.123456) can0 12F#0011223344556677
    char *p = strchr(line, '(');
    if (!p) continue;
    double ts = strtod(p + 1, &p);
    p = strchr(p, ')');
    if (!p) continue;
    p++;
    while (*p == ' ') p++;
    char iface[24];
    int k = 0;
    while (*p && *p != ' ' && k < 23) iface[k++] = *p++;
    iface[k] = 0;
    while (*p == ' ') p++;
    char *hash = strchr(p, '#');
    if (!hash) continue;
    Frame fr{};
    const int idLen = hash - p;
    fr.id = strtoul(p, nullptr, 16);
    if (idLen > 3) fr.flags |= FF_EXT;
    if (hash[1] == 'R') { fr.flags |= FF_RTR; fr.dlc = 0; }
    else fr.dlc = parseHexBytes(hash + 1, fr.data, 8);
    fr.bus = R.mode == 1 ? BUS_A : R.mode == 2 ? BUS_B : ifaceToBus(iface);

    if (t0 < 0) { t0 = ts; start = esp_timer_get_time(); }
    const int64_t due = start + (int64_t)((ts - t0) / R.speed * 1e6);
    for (;;) {
      int64_t wait = due - esp_timer_get_time();
      if (wait <= 0 || R.stop) break;
      if (wait > 2000) vTaskDelay(pdMS_TO_TICKS(wait / 1000 - 1));
      else delayMicroseconds(wait);
    }
    if (R.skipSim && simOwnsId(fr.id, fr.bus)) continue;
    if (canSend(fr)) R.sent++;
  }
  f.close();
  R.active = false;
  vTaskDelete(nullptr);
}

bool replayStart(const String &path, uint8_t busMode, bool loop, bool skipSim, float speed, String &err) {
  if (R.active) { err = "replay already running"; return false; }
  if (!LittleFS.exists(path)) { err = "file not found"; return false; }
  R.path = path;
  R.mode = busMode;
  R.loop = loop;
  R.skipSim = skipSim;
  R.speed = speed > 0.05f ? speed : 1;
  R.sent = R.pos = R.size = 0;
  R.err = "";
  R.stop = false;
  R.active = true;
  xTaskCreatePinnedToCore(replayTask, "replay", 6144, nullptr, 6, nullptr, 1);
  return true;
}
void replayStop() { R.stop = true; }

// =================================================================== A<->B self test
static volatile uint8_t s_testSeen = 0;
static String s_testResult = "not run";
static volatile bool s_testRunning = false;

static void testHook(const Frame &f) {
  if (f.dir != DIR_RX || f.dlc != 8 || memcmp(f.data, "WAKEYTST", 8) != 0) return;
  if (f.id == 0x7A1 && f.bus == BUS_B) s_testSeen |= 1;
  if (f.id == 0x7A2 && f.bus == BUS_A) s_testSeen |= 2;
}

static void selfTestTask(void *) {
  s_testSeen = 0;
  canSetRxHook(testHook);
  Frame f{};
  f.dlc = 8;
  memcpy(f.data, "WAKEYTST", 8);
  f.id = 0x7A1; f.bus = BUS_A;
  bool okA = canSend(f);
  vTaskDelay(pdMS_TO_TICKS(150));
  f.id = 0x7A2; f.bus = BUS_B;
  bool okB = canSend(f);
  vTaskDelay(pdMS_TO_TICKS(150));
  canSetRxHook(nullptr);
  char buf[160];
  snprintf(buf, sizeof buf, "A->B: %s, B->A: %s%s%s",
           (s_testSeen & 1) ? "OK" : "FAIL", (s_testSeen & 2) ? "OK" : "FAIL",
           okA ? "" : " (A could not queue TX)", okB ? "" : " (B could not queue TX)");
  s_testResult = buf;
  s_testRunning = false;
  vTaskDelete(nullptr);
}

void selfTestStart() {
  if (s_testRunning) return;
  s_testRunning = true;
  s_testResult = "running...";
  xTaskCreate(selfTestTask, "selftest", 4096, nullptr, 5, nullptr);
}

// =================================================================== JSON
static void hex8(const uint8_t *d, uint8_t n, char *out) {
  static const char *H = "0123456789ABCDEF";
  int k = 0;
  for (int i = 0; i < n; i++) {
    if (i) out[k++] = ' ';
    out[k++] = H[d[i] >> 4];
    out[k++] = H[d[i] & 15];
  }
  out[k] = 0;
}

void profileJson(JsonDocument &doc) {
  Lock l;
  doc["name"] = P.name;
  doc["title"] = P.title;
  doc["description"] = P.description;
  doc["rev"] = s_rev;
  JsonArray br = doc["bitrate"].to<JsonArray>();
  br.add(P.bitrate[0]);
  br.add(P.bitrate[1]);
  JsonArray outs = doc["outputs"].to<JsonArray>();
  for (const Output &o : P.outputs) {
    JsonObject x = outs.add<JsonObject>();
    x["gpio"] = o.gpio;
    x["name"] = o.name;
    x["on"] = o.mask;
  }
  JsonObject ign = doc["ignition"].to<JsonObject>();
  ign["control"] = P.termCtl >= 0 ? P.controls[P.termCtl].key : "";
  ign["start"] = P.startIdx;
  ign["run"] = P.runIdx;
  ign["crank_ms"] = P.crankMs;
  ign["sleep_after_s"] = P.sleepAfterS;
  JsonArray cs = doc["controls"].to<JsonArray>();
  for (const Control &c : P.controls) {
    JsonObject o = cs.add<JsonObject>();
    o["key"] = c.key;
    o["label"] = c.label;
    o["type"] = c.type;
    o["unit"] = c.unit;
    o["group"] = c.group;
    o["min"] = c.min;
    o["max"] = c.max;
    o["step"] = c.step;
    o["default"] = c.def;
    if (!c.options.empty()) {
      JsonArray op = o["options"].to<JsonArray>();
      for (const String &s : c.options) op.add(s);
    }
  }
  JsonArray ms = doc["messages"].to<JsonArray>();
  for (const Msg &m : P.msgs) {
    JsonObject o = ms.add<JsonObject>();
    o["name"] = m.name;
    o["id"] = m.id;
    o["ext"] = m.ext;
    o["period"] = m.period;
    o["dlc"] = m.dlc;
    o["active"] = m.activeMask;
    o["bus"] = m.bus;
    o["event"] = m.event;
    if (m.note.length()) o["note"] = m.note;
  }
}

void statusJson(JsonDocument &doc) {
  Lock l;
  doc["t"] = "status";
  doc["rev"] = s_rev;
  doc["profile"] = P.name;
  doc["sim"] = (bool)s_sim;
  doc["drive"] = (bool)s_drive.on;
  doc["sleeping"] = s_sleeping;
  doc["cranking"] = s_crankUntil != 0;
  doc["uptime"] = millis() / 1000;
  doc["heap"] = ESP.getFreeHeap();
  doc["drops"] = g_sniffDrops;
  doc["time"] = (uint32_t)time(nullptr);
  JsonArray ov = doc["outputs"].to<JsonArray>();
  for (const Output &o : P.outputs) ov.add(o.on);
  JsonArray vals = doc["values"].to<JsonArray>();
  for (const Control &c : P.controls) vals.add(c.val);
  JsonArray ms = doc["msgs"].to<JsonArray>();
  char hx[32];
  for (const Msg &m : P.msgs) {
    JsonArray a = ms.add<JsonArray>();
    a.add(m.enabled ? 1 : 0);
    a.add(m.bus);
    hex8(m.last, m.dlc, hx);
    a.add(hx);
    a.add(m.txCount);
  }
  JsonArray bs = doc["buses"].to<JsonArray>();
  for (uint8_t b = 0; b < BUS_COUNT; b++) {
    BusStats s = canStats(b);
    JsonObject o = bs.add<JsonObject>();
    o["name"] = g_settings.busName[b];
    o["state"] = busStateName(s.state);
    o["bitrate"] = s.bitrate;
    o["listen"] = s.listenOnly;
    o["rx"] = s.rx;
    o["tx"] = s.tx;
    o["txErr"] = s.txErr;
    o["rxDrop"] = s.rxDrop;
    o["tec"] = s.tec;
    o["rec"] = s.rec;
    o["err"] = s.err;
  }
  JsonArray pa = doc["periodic"].to<JsonArray>();
  for (const Periodic &p : s_periodic) {
    JsonObject o = pa.add<JsonObject>();
    o["bus"] = p.f.bus;
    o["id"] = p.f.id;
    o["ext"] = (p.f.flags & FF_EXT) != 0;
    hex8(p.f.data, p.f.dlc, hx);
    o["data"] = hx;
    o["period"] = p.period;
  }
  JsonObject r = doc["replay"].to<JsonObject>();
  r["active"] = (bool)R.active;
  r["file"] = R.path;
  r["sent"] = R.sent;
  r["pos"] = R.pos;
  r["size"] = R.size;
  r["err"] = R.err;
  doc["selftest"] = s_testResult;
}

void begin() {
  s_mx = xSemaphoreCreateRecursiveMutex();
  xTaskCreatePinnedToCore(schedTask, "sched", 6144, nullptr, 10, nullptr, 1);
}

}  // namespace engine
