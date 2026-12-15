#!/usr/bin/env python3
"""Offline checker for Wakey profiles.

Mirrors the frame builder in src/engine.cpp so you can validate a profile and
preview the exact bytes Wakey will transmit, without hardware.

  python3 tools/wakey_profile.py data/profiles/bmw-f-zgw-bench.json
  python3 tools/wakey_profile.py data/profiles/bmw-f-zgw-bench.json --set terminal=kl15 speed=50 --frames 3
  python3 tools/wakey_profile.py data/profiles/*.json --check        # validate only (used in CI)
"""
import argparse
import json
import math
import sys
import time

ALLOWED_GPIO = {4, 5, 14, 15, 16, 17, 18, 21, 38, 39, 40, 41, 42}


class ProfileError(Exception):
    pass


def num(v, default=0):
    if v is None:
        return default
    if isinstance(v, bool):
        return int(v)
    if isinstance(v, str):
        return int(v, 0)
    return v


def hexbytes(s):
    if isinstance(s, list):
        return [num(x) for x in s]
    s = s.replace(",", " ")
    if " " not in s.strip():
        return [int(s[i:i + 2], 16) for i in range(0, len(s), 2)]
    return [int(x, 16) for x in s.split()]


def crc8(data, poly, crc):
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = ((crc << 1) ^ poly) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc


def put_bits(buf, start, length, raw, big=False):
    if big and start % 8 == 0 and length % 8 == 0:
        nb = length // 8
        for i in range(nb):
            buf[start // 8 + i] = (raw >> (8 * (nb - 1 - i))) & 0xFF
        return
    for i in range(length):
        bit = start + i
        if (raw >> i) & 1:
            buf[bit // 8] |= 1 << (bit % 8)
        else:
            buf[bit // 8] &= ~(1 << (bit % 8)) & 0xFF


def clamp_raw(v, length, signed):
    r = int(math.floor(v + 0.5)) if v >= 0 else -int(math.floor(-v + 0.5))  # llround
    if signed:
        lo, hi = -(1 << (length - 1)), (1 << (length - 1)) - 1
        return max(lo, min(hi, r)) & ((1 << length) - 1)
    return max(0, min((1 << length) - 1, r))


class Profile:
    def __init__(self, path):
        with open(path, encoding="utf-8") as f:
            self.p = json.load(f)
        p = self.p
        self.controls = p.get("controls", [])
        self.keys = [c["key"] for c in self.controls]
        if len(set(self.keys)) != len(self.keys):
            raise ProfileError("duplicate control keys")
        self.values = {}
        for c in self.controls:
            t = c.get("type", "slider")
            if t == "select":
                if not c.get("options"):
                    raise ProfileError(f"select '{c['key']}' has no options")
                d = c.get("default", 0)
                self.values[c["key"]] = c["options"].index(d) if isinstance(d, str) else d
            else:
                self.values[c["key"]] = c.get("default", c.get("min", 0) if t == "slider" else 0)
        ign = p.get("ignition", {})
        self.term = ign.get("control", "terminal")
        self.term_opts = next((c["options"] for c in self.controls if c["key"] == self.term), None)
        for o in p.get("outputs", []):
            if o.get("gpio") not in ALLOWED_GPIO:
                raise ProfileError(f"output gpio {o.get('gpio')} not allowed")
            for s in o.get("on", []):
                self.term_index(s)
        self.msgs = []
        for m in p.get("messages", []):
            self.msgs.append(self.parse_msg(m))
        if len(self.msgs) > 128:
            raise ProfileError("too many messages")
        self.counters = {}
        self.accums = {}

    def term_index(self, name):
        if self.term_opts is None:
            raise ProfileError("profile has no ignition control")
        try:
            return [o.lower() for o in self.term_opts].index(name.lower())
        except ValueError:
            raise ProfileError(f"unknown ignition state '{name}'")

    def parse_msg(self, m):
        name = m.get("name", "")
        data = hexbytes(m.get("data", ""))
        dlc = num(m.get("dlc"), len(data) or 8)
        if dlc > 8:
            raise ProfileError(f"{name}: dlc > 8")
        tmpl = (data + [0] * 8)[:8]
        mask = 0xFFFFFFFF
        if "active" in m:
            mask = 0
            for a in m["active"]:
                mask |= 1 << self.term_index(a)
        fields = []
        for f in m.get("fields", []):
            t = f.get("type", "signal")
            if t not in ("counter", "signal", "map", "flag", "accum", "crc8", "sum"):
                raise ProfileError(f"{name}: unknown field type '{t}'")
            if t not in ("crc8", "sum"):
                if "byte" in f:
                    start, length = num(f["byte"]) * 8, num(f.get("len"), 8)
                else:
                    start, length = num(f.get("start")), num(f.get("len"), 8)
                if length == 0 or length > 64 or start + length > 64:
                    raise ProfileError(f"{name}: bit range outside 8 bytes")
                f = dict(f, _start=start, _len=length)
                if t != "counter":
                    src = f.get("src") or f.get("ctl")
                    if src is None and "value" not in f:
                        raise ProfileError(f'{name}: field needs "ctl"')
                    if src and not src.startswith("$") and src not in self.keys:
                        raise ProfileError(f"{name}: unknown control '{src}'")
                if t == "map" and not f.get("values"):
                    raise ProfileError(f"{name}: map without values")
            if "min_ignition" in f:
                f = dict(f, _min_term=self.term_index(f["min_ignition"]))
            fields.append(f)
        return dict(m, _id=num(m["id"]), _dlc=dlc, _tmpl=tmpl, _mask=mask, _fields=fields,
                    _enabled=m.get("enabled", True), _bus=1 if str(m.get("bus", "A")) in ("B", "b", "1") else 0)

    def source(self, f, now):
        src = f.get("src") or f.get("ctl")
        if src is None:
            return float(f.get("value", 0))
        if src.startswith("$"):
            t = time.localtime(now)
            return {"$hour": t.tm_hour, "$minute": t.tm_min, "$second": t.tm_sec, "$day": t.tm_mday,
                    "$month": t.tm_mon, "$year": t.tm_year, "$uptime": 0}[src]
        return float(self.values[src])

    def build(self, mi, now=None, dt=0.1):
        m = self.msgs[mi]
        now = now or time.time()
        out = list(m["_tmpl"])
        term = int(self.values.get(self.term, 0))
        for pss in (0, 1):
            for fi, f in enumerate(m["_fields"]):
                t = f.get("type", "signal")
                if (pss == 0) == (t in ("crc8", "sum")):
                    continue
                gated = "_min_term" in f and term < f["_min_term"]
                key = (mi, fi)
                if t == "counter":
                    cur = self.counters.get(key, num(f.get("min"), 0))
                    put_bits(out, f["_start"], f["_len"], cur)
                    cur += num(f.get("step"), 1)
                    if cur > num(f.get("max"), (1 << min(f["_len"], 16)) - 1):
                        cur = num(f.get("min"), 0)
                    self.counters[key] = cur
                elif t == "signal":
                    big = f.get("endian") == "big"
                    if gated:
                        put_bits(out, f["_start"], f["_len"], num(f.get("fallback"), 0), big)
                        continue
                    scale = float(f.get("scale", 1)) or 1
                    raw = (self.source(f, now) - float(f.get("offset", 0))) / scale
                    put_bits(out, f["_start"], f["_len"], clamp_raw(raw, f["_len"], f.get("signed", False)), big)
                elif t == "map":
                    vals = [num(v) for v in f["values"]]
                    v = num(f.get("fallback"), 0)
                    if not gated:
                        idx = max(0, min(len(vals) - 1, int(round(self.source(f, now)))))
                        v = vals[idx]
                    put_bits(out, f["_start"], f["_len"], v & 0xFFFFFFFF, f.get("endian") == "big")
                elif t == "flag":
                    on = not gated and self.source(f, now) != 0
                    onv = num(f.get("on"), 1 if f["_len"] == 1 else (1 << min(f["_len"], 30)) - 1)
                    put_bits(out, f["_start"], f["_len"], onv if on else num(f.get("off"), 0))
                elif t == "accum":
                    acc = self.accums.get(key, 0.0)
                    if not gated:
                        acc += self.source(f, now) * float(f.get("scale", 1)) * dt
                    acc %= 2 ** f["_len"]
                    self.accums[key] = acc
                    put_bits(out, f["_start"], f["_len"], int(acc))
                elif t == "crc8":
                    c = num(f.get("init"), 0xFF)
                    poly = num(f.get("poly"), 0x1D)
                    c = crc8(hexbytes(f["pre"]) if "pre" in f else [], poly, c)
                    lo, hi = num(f.get("from"), 1), num(f.get("to"), m["_dlc"] - 1)
                    c = crc8(out[lo:hi + 1], poly, c)
                    c = crc8(hexbytes(f["post"]) if "post" in f else [], poly, c)
                    out[num(f.get("byte"), 0)] = c ^ num(f.get("xor"), 0xFF)
                elif t == "sum":
                    s = num(f.get("add"), 0)
                    lo, hi = num(f.get("from"), 1), num(f.get("to"), m["_dlc"] - 1)
                    s += sum(out[lo:hi + 1])
                    if f.get("add_id"):
                        s += (m["_id"] & 0xFF) + ((m["_id"] >> 8) & 0xFF)
                    out[num(f.get("byte"), 0)] = (s & 0xFF) ^ num(f.get("xor"), 0)
        return out[:m["_dlc"]]

    def set(self, key, value):
        c = next((c for c in self.controls if c["key"] == key), None)
        if c is None:
            raise ProfileError(f"unknown control '{key}'")
        opts = [o.lower() for o in c.get("options", [])]
        if c.get("type") == "select" and value.lower() in opts:   # option name first ("6" = the option "6")
            self.values[key] = opts.index(value.lower())
        elif c.get("type") == "select" and not value.lstrip("-").isdigit():
            raise ProfileError(f"'{value}' is not an option of {key}")
        else:
            self.values[key] = float(value)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("profiles", nargs="+")
    ap.add_argument("--set", nargs="*", default=[], metavar="KEY=VALUE")
    ap.add_argument("--frames", type=int, default=1, help="frames to build per message (shows counters/CRC)")
    ap.add_argument("--check", action="store_true", help="only validate")
    a = ap.parse_args()
    bad = 0
    for path in a.profiles:
        try:
            p = Profile(path)
            for kv in a.set:
                k, v = kv.split("=", 1)
                p.set(k, v)
        except (ProfileError, ValueError, KeyError, json.JSONDecodeError) as e:
            print(f"FAIL {path}: {e}")
            bad += 1
            continue
        if a.check:
            print(f"ok   {path}: {len(p.msgs)} messages, {len(p.controls)} controls")
            continue
        term = int(p.values.get(p.term, 0))
        print(f"# {p.p.get('name')}  ({path})")
        print(f"# ignition = {p.term_opts[term] if p.term_opts else '-'}")
        for i, m in enumerate(p.msgs):
            active = (m["_mask"] >> term) & 1
            state = "" if m["_enabled"] and active else ("  (disabled)" if not m["_enabled"] else "  (not sent in this state)")
            for k in range(a.frames):
                data = " ".join(f"{b:02X}" for b in p.build(i))
                print(f"{'AB'[m['_bus']]}  {m['_id']:03X}  [{m['_dlc']}]  {data:<24} {m['name'] if k == 0 else ''}{state if k == 0 else ''}")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
