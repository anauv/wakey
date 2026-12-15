# HTTP / WebSocket API

The web UI uses this API, and you can script against it too (for example with `curl` from a test rig). All POST bodies are JSON unless noted otherwise. Replies are `{"ok":true}`, or `{"ok":false,"error":"…"}` with HTTP 400.

| Method | Path | Body / result |
|---|---|---|
| GET | `/api/profile` | Active profile description (controls, messages, ignition, outputs, bitrate hint) |
| GET | `/api/status` | Live state (same as the WebSocket status message) |
| POST | `/api/sim` | `{"on": true}`: master switch for sending |
| POST | `/api/ignition` | `{"state": "kl15", "sim": true}`. `sim` is optional and switches sending on or off at the same time |
| POST | `/api/control` | `{"key": "speed", "value": 50}`. Select controls take an option name or an index |
| POST | `/api/message` | `{"index": 3, "enabled": false, "bus": 1, "send": true}`. All fields optional; `send` sends an event frame now |
| POST | `/api/uds` | `{"ecu": "63", "bus": 0, "data": "22 F1 90"}`. Diagnostic request (1–6 bytes) with BMW addressing (6F1 → 6xx). Leave `bus` out to try A, then B. Results appear in `status.uds` |
| POST | `/api/uds-scan` | Read the VIN (22 F1 90) from all known F-series modules on both buses |
| POST | `/api/uds-write-vin` | `{"vin": "WBA...", "ecu": "10", "bus": 0, "session": true, "confirm": true}`. Writes the 17-char VIN with UDS 2E F1 90 (ISO-TP). `confirm` is required. The module may demand security access |
| POST | `/api/uds-clear` | Clear the diagnosis results |
| POST | `/api/send` | `{"bus": 0, "id": "12F", "data": "00 11 22", "ext": false, "period": 0}`. A non-zero `period` (ms) adds a periodic frame |
| POST | `/api/periodic/delete` | `{"index": 0}` |
| GET | `/api/profiles` | List of profiles on the board |
| POST | `/api/profile/load` | `{"name": "bmw-e-cas3"}` (also saved as the start-up profile) |
| POST | `/api/profile/save?name=x` | Raw profile JSON as the body. Validated before it is written |
| POST | `/api/profile/delete` | `{"name": "x"}` |
| GET | `/profiles/<name>.json` | Raw profile file |
| GET | `/api/logs` | Log files on the board, plus filesystem usage |
| POST | `/api/logs` | multipart upload of a candump `.log` |
| GET | `/logs/<file>` | Download a log |
| POST | `/api/log-delete` | `{"name": "file.log"}` |
| POST | `/api/replay` | `{"name": "file.log", "mode": 0, "loop": false, "skipSim": true, "speed": 1.0}`. Modes: 0 = by interface name, 1 = all to A, 2 = all to B |
| POST | `/api/replay-stop` | |
| POST | `/api/selftest` | Starts the A↔B loop-back test. The result appears in `status.selftest` |
| POST | `/api/time` | `{"epoch": 1700000000, "tz": 60}`. Sets the clock used by `$hour` and the other clock sources |
| GET/POST | `/api/settings` | Wi-Fi, bus names/bitrates/listen-only, MCP2518FD clock, autostart. A POST reboots unless you send `"reboot": false` |
| POST | `/api/reboot` | |
| POST | `/api/update` | multipart firmware `.bin`. Add `?fs=1` for a LittleFS image |

## WebSocket `/ws`

- **Text messages** arrive every 250 ms with `{"t":"status", …}`: sending state, control values, live bytes of each profile frame, bus counters and states, replay progress.
- **Binary messages** carry batches of sniffed frames. Each frame is 20 bytes, little-endian:

  | Offset | Size | Field |
  |---|---|---|
  | 0 | u32 | timestamp, µs (wraps every ~71 min) |
  | 4 | u32 | CAN ID |
  | 8 | u8 | bus (0 = A, 1 = B) |
  | 9 | u8 | direction (0 = RX, 1 = TX by Wakey) |
  | 10 | u8 | DLC |
  | 11 | u8 | flags (bit 0 extended, bit 1 RTR) |
  | 12 | 8 × u8 | data |

- Send `{"t":"time","epoch":…,"tz":…}` to set the clock. The UI does this when it connects.
