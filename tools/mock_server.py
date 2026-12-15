#!/usr/bin/env python3
"""Run the Wakey web UI on your PC against a simulated board (no hardware).

  pip install aiohttp
  python3 tools/mock_server.py            # then open http://localhost:8080

Implements the same REST + WebSocket API as the firmware. Profile frames are
built with tools/wakey_profile.py, and a fake "car" adds some RX traffic so
the sniffer has something to show. For UI development only.
"""
import asyncio
import json
import math
import os
import random
import struct
import sys
import time

from aiohttp import web, WSMsgType

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
from wakey_profile import Profile, ProfileError, hexbytes  # noqa: E402

DATA = os.path.join(ROOT, "data")
LOGS = os.path.join(ROOT, ".mock-logs")
os.makedirs(LOGS, exist_ok=True)

state = {
    "sim": False, "drive": False, "profile": "bmw-f-zgw-bench", "rev": 1, "crank_until": 0, "off_since": time.time(),
    "periodic": [], "selftest": "not run", "uds": [], "replay": {"active": False, "file": "", "sent": 0, "pos": 0, "size": 0, "err": ""},
    "buses": [dict(name="K-CAN2", bitrate=500000, listen=False, rx=0, tx=0), dict(name="PT-CAN", bitrate=500000, listen=False, rx=0, tx=0)],
    "mcpOscMHz": 40, "wifiMode": 0, "apSsid": "Wakey-MOCK", "staSsid": "", "hostname": "wakey", "autostart": True, "autoIgnition": "kl15",
    "rdc": {"enabled": False, "pressure": [2.5, 2.5, 2.5, 2.5], "temp": [25, 25, 25, 25],
            "served": 0, "lastDid": 0, "lastReq": 0, "lastBus": 0},
    "idrive": {"enabled": False, "bus": 0, "sent": 0},
}
_id = {"rot": 0, "cat": 0, "sel": 0, "state": 0, "c264": 0, "c267": 0, "hb": 4, "last": 0.0}
prof: Profile = None
msg_state = []
clients = set()
outq = []
t0 = time.monotonic()


def load(name):
    global prof, msg_state
    prof = Profile(os.path.join(DATA, "profiles", name + ".json"))
    msg_state = [dict(enabled=m["_enabled"], bus=m["_bus"], last="", tx=0, next=0) for m in prof.msgs]
    state["profile"] = name
    state["rev"] += 1


def term():
    return int(prof.values.get(prof.term, 0))


def frame(bus, fid, data, dirn, ext=False):
    ts = int((time.monotonic() - t0) * 1e6) & 0xFFFFFFFF
    d = bytes(data[:8]).ljust(8, b"\0")
    outq.append(struct.pack("<IIBBBB8s", ts, fid, bus, dirn, len(data), 1 if ext else 0, d))
    state["buses"][bus]["tx" if dirn else "rx"] += 1


def profile_json():
    p = prof.p
    ign = p.get("ignition", {})
    opts = prof.term_opts or []
    idx = lambda n: [o.lower() for o in opts].index(n) if n in opts else -1  # noqa: E731
    controls = []
    for c in prof.controls:
        c2 = dict(c)
        if c.get("type") == "select":
            c2.update(min=0, max=len(c["options"]) - 1, step=1, default=prof.values[c["key"]])
        elif c.get("type") == "toggle":
            c2.update(min=0, max=1, step=1)
        c2.setdefault("unit", "")
        c2.setdefault("group", "")
        controls.append(c2)
    outs = [dict(gpio=o["gpio"], name=o["name"], on=sum(1 << idx(s) for s in o["on"])) for o in p.get("outputs", [])]
    return dict(name=state["profile"], title=p.get("name"), description=p.get("description", ""), rev=state["rev"],
                bitrate=p.get("bitrate", [0, 0]), outputs=outs,
                ignition=dict(control=prof.term, start=idx(ign.get("start", "start")), run=idx(ign.get("run", "running")),
                              crank_ms=ign.get("crank_ms", 1200), sleep_after_s=ign.get("sleep_after_s", 0)),
                controls=controls,
                messages=[dict(name=m["name"], id=m["_id"], ext=m["_id"] > 0x7FF, period=m.get("period", 0), event=bool(m.get("event")), dlc=m["_dlc"],
                               active=m["_mask"], bus=m["_bus"], note=m.get("note", "")) for m in prof.msgs])


def status_json():
    sleep = prof.p.get("ignition", {}).get("sleep_after_s", 0)
    sleeping = bool(sleep and term() == 0 and time.time() - state["off_since"] > sleep)
    outs = []
    for o in prof.p.get("outputs", []):
        outs.append(state["sim"] and prof.term_opts[term()] in o["on"])
    return dict(t="status", rev=state["rev"], profile=state["profile"], sim=state["sim"], drive=state["drive"], sleeping=sleeping,
                cranking=state["crank_until"] > 0, uptime=int(time.monotonic() - t0), heap=200000, drops=0,
                time=int(time.time()), outputs=outs,
                values=[prof.values[c["key"]] for c in prof.controls],
                msgs=[[1 if s["enabled"] else 0, s["bus"], s["last"], s["tx"]] for s in msg_state],
                buses=[dict(b, state="ok", txErr=0, rxDrop=0, tec=0, rec=0, err="") for b in state["buses"]],
                periodic=[dict(bus=p["bus"], id=p["id"], ext=p["ext"], data=" ".join(f"{x:02X}" for x in p["data"]), period=p["period"]) for p in state["periodic"]],
                replay=state["replay"], selftest=state["selftest"],
                uds=dict(busy=False, pending=0, results=state["uds"][-24:]),
                rdc=state["rdc"], idrive=state["idrive"])


_drive = {"target": 50.0, "dwell": 0.0, "last": 0.0}


def drive_step(now):
    d = _drive
    if now - d["last"] < 0.1:
        return
    dt = min(0.5, now - d["last"])
    d["last"] = now
    v = prof.values
    sp = float(v.get("speed", 0) or 0)
    if now >= d["dwell"] and abs(sp - d["target"]) < 4:
        d["target"] = random.choice([0, 30, 50, 70, 90, 120, 50, 80])
        d["dwell"] = now + random.uniform(4, 12)
    acc = 16 if sp < d["target"] - 1 else (-28 if sp > d["target"] + 1 else 0)
    sp = max(0.0, sp + acc * dt)
    thr = 0 if acc < 0 else (min(95.0, 25 + (d["target"] - sp) * 1.5) if acc > 0 else 12 + sp * 0.08)
    rpm = 850 + sp * 13 + thr * 9 if (sp > 0.5 or thr > 4) else 800
    steer = 42 * math.sin(now * 0.6) + 16 * math.sin(now * 0.17)
    for key, val in (("speed", round(sp)), ("throttle", round(thr)), ("rpm", round(rpm)), ("steering", round(steer))):
        if key in v:
            v[key] = val
    for c in prof.controls:
        if c["key"] == "gear" and "D" in c.get("options", []) and sp > 2:
            v["gear"] = c["options"].index("D")


def idrive_step(now):
    r = state["idrive"]
    if not r["enabled"] or now - _id["last"] < 0.1:
        return
    _id["last"] = now
    bus = r["bus"]
    v = 0x8000 + _id["rot"]; _id["rot"] = 0
    frame(bus, 0x264, [0xE1, 0xFD, _id["c264"] & 0xFF, v & 0xFF, (v >> 8) & 0xFF, 0x1E], 1)
    st = _id["state"]
    frame(bus, 0x267, [0xE1, 0xFD, _id["c267"] & 0xFF, st, _id["cat"] if st else 0, _id["sel"] if st else 0], 1)
    _id["c264"] = (_id["c264"] + 1) & 0xFF
    _id["c267"] = (_id["c267"] + 1) & 0xFF
    r["sent"] += 2
    if round(now * 10) % 10 == 0:
        frame(bus, 0x273, [0x1D, 0xE1, 0x00, 0xF0, 0xFF, 0x7F, 0xDE, _id["hb"] & 0xFF], 1)
        frame(bus, 0x277, [0xE1, 0x9D, _id["hb"] & 0xFF, 0xFF], 1)
        _id["hb"] = (_id["hb"] + 1) & 0xFF


async def scheduler():
    fake_next = 0
    while True:
        await asyncio.sleep(0.005)
        now = time.monotonic()
        idrive_step(now)
        if state["crank_until"] and time.time() >= state["crank_until"]:
            prof.values[prof.term] = [o.lower() for o in prof.term_opts].index(prof.p["ignition"].get("run", "running"))
            state["crank_until"] = 0
        if state["drive"] and state["sim"] and term() > 0:
            drive_step(now)
        st = status_json()
        if state["sim"] and not st["sleeping"]:
            for i, m in enumerate(prof.msgs):
                s = msg_state[i]
                if not s["enabled"] or not (m["_mask"] >> term()) & 1 or now < s["next"]:
                    continue
                period = m.get("period") or 2000  # mock: event frames repeat every 2 s
                s["next"] = now + period / 1000
                data = prof.build(i, dt=period / 1000)
                s["last"] = " ".join(f"{b:02X}" for b in data)
                s["tx"] += 1
                frame(s["bus"], m["_id"], data, 1)
        for p in state["periodic"]:
            if now >= p["next"]:
                p["next"] = now + p["period"] / 1000
                frame(p["bus"], p["id"], p["data"], 1, p["ext"])
        # fake car traffic: KOMBI NM + a few changing frames
        if now >= fake_next and term() > 0:
            fake_next = now + 0.1
            frame(1, 0x560, [0, 0, 0, 0, 0xFE, 0, 0, 0x60], 0)
            frame(1, 0x2CA, [0x66, 0x69 + random.randint(0, 2)], 0)
            frame(0, 0x2F8, [time.localtime().tm_hour, time.localtime().tm_min, time.localtime().tm_sec, 15, 0xCF, 0xEA, 0x07, 0xF5], 0)
            frame(0, 0x510, [0, 0, 0, 0, 0xFF, 0xFF, 0, 0x10], 0)


async def broadcaster():
    last_status = 0
    while True:
        await asyncio.sleep(0.04)
        if outq:
            blob = b"".join(outq)
            outq.clear()
            for ws in list(clients):
                try:
                    await ws.send_bytes(blob)
                except Exception:
                    clients.discard(ws)
        if time.monotonic() - last_status > 0.25:
            last_status = time.monotonic()
            msg = json.dumps(status_json())
            for ws in list(clients):
                try:
                    await ws.send_str(msg)
                except Exception:
                    clients.discard(ws)


def ok(**kw):
    return web.json_response(dict(ok=True, **kw))


def err(m):
    return web.json_response(dict(ok=False, error=m), status=400)


async def ws_handler(req):
    ws = web.WebSocketResponse()
    await ws.prepare(req)
    clients.add(ws)
    async for m in ws:
        if m.type == WSMsgType.ERROR:
            break
    clients.discard(ws)
    return ws


async def api(req):
    path = req.path
    body = {}
    if req.method == "POST" and req.content_type == "application/json":
        body = await req.json()
    if path == "/api/profile":
        return web.json_response(profile_json())
    if path == "/api/status":
        return web.json_response(status_json())
    if path == "/api/sim":
        state["sim"] = bool(body.get("on"))
        return ok()
    if path == "/api/drive":
        on = bool(body.get("on"))
        state["drive"] = on
        if on:
            state["sim"] = True
        return ok()
    if path == "/api/idrive":
        r = state["idrive"]
        if "enabled" in body or "bus" in body:
            if "enabled" in body:
                r["enabled"] = bool(body["enabled"])
            r["bus"] = int(body.get("bus", r["bus"]))
        if "rotate" in body:
            _id["rot"] = max(-400, min(400, int(body["rotate"])))
        if "cat" in body:
            _id["cat"] = int(str(body.get("cat", "0")), 16)
            _id["sel"] = int(str(body.get("sel", "0")), 16)
            _id["state"] = 1 if body.get("down") else 0
        return ok()
    if path == "/api/rdc":
        r = state["rdc"]
        if "enabled" in body:
            r["enabled"] = bool(body["enabled"])
        if isinstance(body.get("pressure"), list):
            r["pressure"] = [max(0.0, min(6.3, float(x))) for x in body["pressure"][:4]]
        if isinstance(body.get("temp"), list):
            r["temp"] = [max(-40, min(120, int(x))) for x in body["temp"][:4]]
        # pretend the cluster polled, so the live counter moves in the preview
        if r["enabled"]:
            r["served"] += 1
            r["lastDid"], r["lastReq"], r["lastBus"] = 0xDCC1, 0x60, 1
        return ok()
    if path in ("/api/ignition", "/api/control"):
        if "sim" in body:
            state["sim"] = bool(body["sim"])
        key = prof.term if path == "/api/ignition" else body.get("key")
        val = body.get("state") if path == "/api/ignition" else body.get("value")
        try:
            prof.set(key, str(val))
        except (ProfileError, ValueError):
            return err("unknown value")
        if key == prof.term:
            ign = prof.p.get("ignition", {})
            name = prof.term_opts[term()]
            state["crank_until"] = time.time() + ign.get("crank_ms", 1200) / 1000 if name == ign.get("start", "start") else 0
            if term() == 0:
                state["off_since"] = time.time()
        return ok()
    if path == "/api/message":
        s = msg_state[body["index"]]
        if body.get("enabled") is not None:
            s["enabled"] = bool(body["enabled"])
        if body.get("bus") is not None:
            s["bus"] = int(body["bus"])
        if body.get("send"):
            s["next"] = 0
        return ok()
    if path == "/api/send":
        fid = int(str(body.get("id")), 16)
        data = hexbytes(body.get("data", "") or "00")[:8]
        if body.get("period"):
            state["periodic"].append(dict(bus=body.get("bus", 0), id=fid, ext=bool(body.get("ext")), data=data, period=body["period"], next=0))
        else:
            frame(body.get("bus", 0), fid, data, 1, bool(body.get("ext")))
        return ok()
    if path == "/api/periodic/delete":
        state["periodic"].pop(body["index"])
        return ok()
    if path == "/api/profiles":
        d = os.path.join(DATA, "profiles")
        return web.json_response(dict(active=state["profile"], profiles=[dict(name=f[:-5], size=os.path.getsize(os.path.join(d, f))) for f in sorted(os.listdir(d)) if f.endswith(".json")]))
    if path == "/api/profile/load":
        try:
            load(body["name"])
        except (ProfileError, OSError) as e:
            return err(str(e))
        return ok()
    if path == "/api/profile/save":
        return err("saving is disabled in the mock server")
    if path == "/api/selftest":
        state["selftest"] = "A->B: OK, B->A: OK (mock)"
        return ok()
    if path == "/api/settings" and req.method == "GET":
        return web.json_response(dict(wifiMode=state["wifiMode"], apSsid=state["apSsid"], staSsid=state["staSsid"], hostname=state["hostname"],
                                      mcpOscMHz=state["mcpOscMHz"], autostart=state["autostart"], autoIgnition=state["autoIgnition"],
                                      profile=state["profile"], bus=[dict(name=b["name"], bitrate=b["bitrate"], listen=b["listen"]) for b in state["buses"]],
                                      ip="127.0.0.1", version="mock"))
    if path == "/api/settings":
        for i, b in enumerate(body.get("bus", [])):
            state["buses"][i].update(name=b["name"], bitrate=b["bitrate"], listen=b["listen"])
        for k in ("wifiMode", "apSsid", "staSsid", "hostname", "mcpOscMHz", "autostart", "autoIgnition"):
            if k in body:
                state[k] = body[k]
        return ok()
    if path == "/api/logs" and req.method == "GET":
        return web.json_response(dict(logs=[dict(name=f, size=os.path.getsize(os.path.join(LOGS, f))) for f in sorted(os.listdir(LOGS))], fsUsed=0, fsTotal=10 << 20))
    if path == "/api/logs":
        reader = await req.multipart()
        part = await reader.next()
        name = os.path.basename(part.filename or "upload.log")
        with open(os.path.join(LOGS, name), "wb") as f:
            f.write(await part.read())
        return ok()
    if path == "/api/uds-scan":
        fake = [(0x10, "ZGW", 0, "WBA5A31010D123456"), (0x60, "KOMBI", 1, "WBA5A31010D123456"), (0x63, "Head unit", 0, "WBAFW11020C987654")]
        for ecu, name, bus, vin in fake:
            raw = "62 F1 90 " + " ".join(f"{ord(c):02X}" for c in vin)
            state["uds"].append(dict(ecu=ecu, name=name, bus=bus, req="22 F1 90", resp=raw, text=vin, ok=True, err=""))
        return ok()
    if path == "/api/uds":
        ecu = int(str(body.get("ecu", "0")), 16)
        state["uds"].append(dict(ecu=ecu, name="", bus=255, req=body.get("data", ""), resp="", text="", ok=False, err="no answer (mock)"))
        return ok()
    if path == "/api/uds-clear":
        state["uds"].clear()
        return ok()
    if path == "/api/uds-write-vin":
        if not body.get("confirm"):
            return err("confirm required")
        vin = str(body.get("vin", "")).upper()
        if len(vin) != 17:
            return err("VIN must be exactly 17 characters")
        ecu = int(str(body.get("ecu", "10")), 16)
        raw = "2E F1 90 " + " ".join(f"{ord(c):02X}" for c in vin)
        # mock: pretend the gateway requires security access
        state["uds"].append(dict(ecu=ecu, name="ZGW", bus=0, req="write VIN " + vin, resp="7F 2E 33",
                                 text="", ok=False, err="security access denied (needs unlock) (NRC 0x33)"))
        return ok()
    if path in ("/api/time", "/api/replay", "/api/replay-stop", "/api/log-delete", "/api/reboot"):
        return ok()
    return err("not implemented in mock")


async def main():
    load(state["profile"])
    app = web.Application(client_max_size=4 << 20)
    app.router.add_get("/ws", ws_handler)
    app.router.add_route("*", "/api/{tail:.*}", api)
    app.router.add_static("/profiles/", os.path.join(DATA, "profiles"))
    app.router.add_static("/logs/", LOGS)
    app.router.add_static("/hardware/", os.path.join(ROOT, "hardware"))
    app.router.add_get("/", lambda r: web.FileResponse(os.path.join(DATA, "www", "index.html")))
    app.router.add_static("/", os.path.join(DATA, "www"))
    runner = web.AppRunner(app)
    await runner.setup()
    port = int(os.environ.get("PORT", 8080))
    await web.TCPSite(runner, "127.0.0.1", port).start()
    print(f"Wakey mock UI on http://localhost:{port}")
    await asyncio.gather(scheduler(), broadcaster())


if __name__ == "__main__":
    asyncio.run(main())
