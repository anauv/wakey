# Profile format

A profile is one JSON file in `data/profiles/` (on the board: `/profiles/<name>.json`). It defines:
- the **controls** shown in the UI,
- the **ignition** behaviour,
- the **messages** Wakey sends periodically,
- optional relay **outputs**.

You can edit profiles in the web UI (Profile tab). They are validated before they are saved. To check one offline:

```bash
python3 tools/wakey_profile.py data/profiles/my-car.json --set terminal=kl15 rpm=2000 --frames 3
```

## Skeleton

```json
{
  "name": "Human readable title",
  "description": "Shown under the controls.",
  "bitrate": [500000, 500000],
  "ignition": {"control": "terminal", "start": "start", "run": "running", "crank_ms": 1200, "sleep_after_s": 20},
  "outputs": [{"gpio": 4, "name": "KL15 relay", "on": ["kl15", "start", "running"]}],
  "controls": [ ... ],
  "messages": [ ... ]
}
```

| Key | Meaning |
|---|---|
| `bitrate` | Recommended bitrate for bus A and bus B. The UI warns if the board's settings differ. `0` = no hint. |
| `ignition.control` | Key of the select control that holds the ignition state. Its **first option must be "off"**: the bus-sleep logic treats index 0 as off. |
| `ignition.start` / `run` | Pressing *start* switches to *run* after `crank_ms`. |
| `ignition.sleep_after_s` | After switching to off, keep sending the frames that are active in "off" for this many seconds, then stop all profile traffic so the bus can sleep. `0` = never stop. |
| `outputs[]` | GPIOs that turn on in the listed ignition states while sending is on. `active_low` is optional. Allowed GPIOs: 4, 5, 14–18, 21, 38–42. |

## Controls

```json
{"key": "terminal", "label": "Ignition", "type": "select", "options": ["off","radio","kl15","start","running"], "default": "off"}
{"key": "speed", "label": "Speed", "type": "slider", "min": 0, "max": 260, "step": 1, "default": 0, "unit": "km/h", "group": "Driving"}
{"key": "handbrake", "label": "Park brake", "type": "toggle", "default": 1, "group": "Body"}
```

- `select`: the value is the option **index** (0, 1, 2…).
- `toggle`: the value is 0 or 1.
- `slider`: a number between `min` and `max`.
- `group`: puts the control on a card with that title.

## Messages

```json
{
  "name": "Vehicle speed (DSC)",
  "id": "0x1A1",
  "bus": "B",
  "period": 20,
  "data": "00 C0 00 00 91",
  "active": ["radio", "kl15", "start", "running"],
  "enabled": true,
  "note": "Free text shown in the Frames tab",
  "fields": [ ... ]
}
```

| Key | Meaning |
|---|---|
| `id` | Number or hex string. IDs above 0x7FF are sent as extended frames, unless you set `"ext": false`. |
| `bus` | `"A"` or `"B"`. You can change it while running from the Frames tab. |
| `period` | Milliseconds, minimum 5. |
| `event` | `true` = an event frame: sent when the bus wakes (again after 2 s and 10 s), whenever its content changes, and when you press *Send* in the Frames tab. With `period` > 0 it also repeats at that interval. Used for 0x388 vehicle type. |
| `data` | The template bytes. `dlc` defaults to the number of bytes. |
| `active` | Ignition states in which the frame is sent. If you leave it out, the frame is sent in all states. |
| `enabled` | `false` = present but off until you switch it on in the UI. |

Each time a frame is built, Wakey starts from `data` and applies the `fields` in two passes:
1. counters, signals, maps, flags and accumulators, in the order listed;
2. checksums (`crc8`, `sum`).

So a checksum always covers the final bytes, including the counter.

### Bit positions

Use either `"byte": n` (and optionally `"len"`, default 8) or `"start": bit, "len": bits`. Bits use **Intel / little-endian numbering**: bit 0 is the least significant bit of byte 0, and bit 12 is bit 4 of byte 1. Multi-byte values are little-endian, which is what BMW uses. Add `"endian": "big"` for a byte-aligned big-endian value.

### Field types

| Type | Example | What it writes |
|---|---|---|
| `counter` | `{"type":"counter","start":8,"len":4,"min":0,"max":14}` | Alive counter. Increases by `step` (default 1) each frame and wraps from `max` back to `min`. |
| `signal` | `{"type":"signal","ctl":"speed","start":16,"len":16,"scale":0.015625}` | `raw = (value − offset) / scale`, rounded and clamped. `scale` and `offset` follow DBC meaning (`physical = raw·scale + offset`). `"signed": true` writes two's complement. |
| `map` | `{"type":"map","ctl":"gear","byte":2,"values":["0x20","0x40","0x60","0x80"]}` | Looks up `values[control value]`. Made for select controls. |
| `flag` | `{"type":"flag","ctl":"high_beam","start":1,"len":1}` | Writes `on` (default: all ones) when the control is non-zero, otherwise `off` (default 0). `"blink_ms": 660` makes it blink while on. |
| `accum` | `{"type":"accum","ctl":"speed","start":0,"len":16,"scale":10}` | Distance-style counter: adds `value · scale` per second and wraps at 2^len. |
| `crc8` | `{"type":"crc8","byte":0,"from":1,"to":7,"poly":"0x1D","init":"0xFF","xor":"0x44"}` | CRC-8 over bytes `from…to`, preceded by optional `pre` bytes and followed by optional `post` bytes. The result is XORed with `xor` and written to `byte`. |
| `sum` | `{"type":"sum","byte":7,"from":0,"to":6,"add":0,"add_id":true}` | 8-bit sum checksum, optionally including the ID bytes, then XORed with `xor`. |

**Sources** (`ctl` or `src`): a control key, or one of `$hour $minute $second $day $month $year $uptime`. The clock comes from the browser when the UI connects. A source can also be a constant: `"value": 2000` with no `ctl`.

**Gating:** add `"min_ignition": "running"` to write `fallback` (default 0) instead of the value while the ignition is below that state. The F-series rpm signal uses this, so the tachometer stays at 0 until the engine "runs".

## BMW F-series CRC8

F-series (BN2010) frames protected by an alive counter use:
- CRC-8, polynomial `0x1D`, init `0xFF`;
- computed over **bytes 1…DLC−1**, so the counter is included;
- XORed with a **constant per message ID**;
- stored in **byte 0**.

The counter is the low nibble of byte 1 and runs **0…14**: 15 is never sent, and some ECUs reject it.

| ID | DLC | `xor` | Frame |
|---|---|---|---|
| 0x12F | 8 | 0x44 | Terminal status (CAS) |
| 0x1A1 | 5 | 0xA9 | Vehicle speed (DSC) |
| 0x0A5 | 8 | 0x9F | Engine speed and torque (DME) |
| 0x0F3 | 8 | 0x7A | Displayed rpm (DME) |
| 0x3F9 | 8 | 0xF1 | Powertrain data 2 (DME) |
| 0x3FD | 5 | 0xD6 | Gear display (EGS) |
| 0x289 | 8 | 0x82 | Cruise control |
| 0x297 | 7 | 0x28 | Seatbelt / occupancy (ACSM) |
| 0x2A7 | 5 | 0x9E | EPS |
| 0x2BB | 5 | 0xDE | Distance (moves the odometer!) |
| 0x369 | 5 | 0xC5 | Tyre pressure |
| 0x36E | 5 | 0xD8 | ABS |
| 0x33B | 6 | 0x6B | ACC |
| 0x3A7 | 7 | 0x4A | Driving mode |
| 0x0D9 | 8 | 0x22 | Accelerator pedal |
| 0x3C | 8 | 0x91 | Vehicle condition (NBT) |

Some sources write these constants for init `0x00` instead (for example 0xB1 for 0x12F). Both forms give the same CRC.

## 0x12F terminal status values (from a real F11 trace)

| State | Byte 1 high nibble (vehicle state) | Byte 2 (terminal) | Byte 3 |
|---|---|---|---|
| off / KL30B | 2 | 0x86 | 0x1C |
| radio (KL R) | 2 | 0x88 | 0xCD |
| KL15 | 5 | 0x8A | 0xDD |
| start (KL50) | B | 0x8D | 0xDD |
| running | 7 | 0x8A | 0xDD |

## Sources

All of these are public community research. Thanks to everyone who published their work.
- superwofy, [E9X-M-CAN-Integration-Module](https://github.com/superwofy/E9X-M-CAN-Integration-Module): BN2000/BN2010 DBC files, F11 traces, notes on 0x12F.
- r00li, [CarCluster](https://github.com/r00li/CarCluster): BMW E- and F-series KOMBI on the bench.
- handmade0octopus, [Gauge.S chassis notes](https://github.com/handmade0octopus/gauge.s-sorek.uk).
- Damien Maguire, [8HP-TCU](https://github.com/damienmaguire/8HP-TCU); [openinverter wiki](https://openinverter.org/wiki/BMW_F-Series_Gear_Lever); [projectgus](https://projectgus.com/2022/07/bmw-f-series-gear-selector-part-three-success/).
- fatihcesur, [bmw-f30-cluster-simhub](https://github.com/fatihcesur/bmw-f30-cluster-simhub): fuel scale, clock, CC-ID catalogue.
- loopybunny, [BMW K-CAN database](https://www.loopybunny.co.uk/CarPC/k_can.html).
- BMW technical training documents (F01, F10 and E90 bus systems), via archive.org.

Values marked *unverified* in the profiles (for example 0x19B airbag, 0x34F park brake on F-series) have only one source. If you confirm or correct them on your bench, please open a pull request.
