# Wakey

*Wakes up your BMW bench.*

**Website, wiring, Wi-Fi setup and web flasher: [anauv.github.io/wakey](https://anauv.github.io/wakey/)**

**An ignition and CAS simulator with a dual-bus CAN sniffer for BMW bench setups. It runs on the LilyGO T-2CAN-FD board.**

Wakey stands in for the CAS on a test bench. It switches the ignition (off / radio / KL15 / start / running) and sends the periodic frames that bring a KOMBI and a head unit to life. It also sends basic car signals: speed, rpm, temperatures, fuel, gear, lights, indicators and the park brake. Both CAN channels can be sniffed at the same time from a web page served by the board over Wi-Fi.

![Bench wiring](hardware/wiring.svg)

## Features

- **CAS / ignition simulation.** Big ignition buttons. START cranks for 1.2 s and then switches to running. The bus is allowed to sleep a set time after OFF.
- **Vehicle signals.** Sliders and toggles are generated from the loaded profile. Alive counters and BMW CRC8 checksums are computed for you.
- **Two CAN buses.** Bus A uses the MCP2518FD controller and bus B uses the ESP32-S3's built-in TWAI controller. Both are galvanically isolated. Bitrate is configurable from 50 kbit/s to 1 Mbit/s, and either bus can be set to listen-only.
- **Sniffer in the browser:**
  - live table per ID with change highlighting and the measured period
  - stream view
  - ID filter (`12F, 100-1FF, !3B4`)
  - bit-level view that shows which bits flipped
- **Recording** to candump `.log` (`can0` = bus A, `can1` = bus B). You can download a recording, or save it on the board and **replay** it at a chosen speed, optionally in a loop. Replay can skip the IDs that Wakey is already sending.
- **Raw frame injector.** Send a frame once or periodically, for up to 32 periodic frames.
- **Vehicle type (F-series 0x388).** Pick model, body, engine, gearbox, steering, country and engine size; Wakey sends it when the bus wakes, like the CAS does. Checked byte for byte against a real F11.
- **Read the VIN from every module** over diagnosis (UDS, `22 F1 90`) with one click, with a warning when modules disagree. F-series cars don't broadcast the VIN on CAN; it lives in each module's coding. You can also send other diagnostic read requests.
- **Write the VIN to the gateway** (`STEUERN_VIN_SCHREIBEN`, UDS `2E F1 90` over ISO-TP), for a bench ZGW or a replaced gateway so the attached modules agree on one VIN. The module usually requires security access; Wakey decodes the response (for example "security access denied"). Write a VIN only on hardware you are entitled to.
- **Network fault memory lock (0x3A0).** One switch, so modules stop storing communication faults for ECUs that aren't on your bench.
- **Profiles are JSON files** that you edit in the web UI. No recompiling is needed to add or fix frames. See [docs/PROFILES.md](docs/PROFILES.md).
- **Optional relay outputs** on spare GPIOs that switch with the ignition, for KL15 or wake wires.
- **Wi-Fi.** The board runs its own access point, or joins your workshop network as `http://wakey.local`.
- **Firmware updates over the air** from the Settings page.
- **A self test** that checks bus A against bus B with one loop-back wire.

## Bundled profiles

| Profile | Use it for | Bus A | Bus B |
|---|---|---|---|
| `bmw-f-zgw-bench` (default) | F01/F10/F25-era bench **with a ZGW** | K-CAN2, 500k (CAS side) | PT-CAN, 500k (KOMBI, DME, DSC side) |
| `bmw-f-kombi-direct` | F10/F30 KOMBI alone, no ZGW | – | PT-CAN, 500k (everything) |
| `bmw-e-cas3` | E6x/E7x/E8x/E9x KOMBI and CCC/CIC | K-CAN, 100k | PT-CAN, 500k |

> **Where does the CAS sit?** On F-series cars the CAS4 is on **K-CAN2 (500 kbit/s)**, not on K-CAN. The KOMBI sits on **PT-CAN**. NBT, NBT EVO and the F20/F30 CIC also sit on K-CAN2. Only an F10 CIC uses K-CAN (100 kbit/s), which the ZGW feeds. So on a ZGW bench, connect bus A to K-CAN2 (ZGW and head unit) and bus B to PT-CAN. The details are in [docs/WIRING.md](docs/WIRING.md).

Frame layouts come from public community research: real F11 traces, superwofy's DBCs, r00li's CarCluster, loopybunny's E-series database and others. Every CRC constant in the F-series profiles was checked against captured frames. The sources are in [docs/PROFILES.md](docs/PROFILES.md#sources).

## Hardware

- **[LilyGO T-2CAN-FD](https://wiki.lilygo.cc/products/industrial-series/t-2can-fd/)** (ESP32-S3-WROOM-1U, 16 MB flash, 8 MB PSRAM):
  - **CAN A** is an MCP2518FD on SPI (CS 10, SCK 12, MOSI 11, MISO 13, INT 8) with a 40 MHz crystal.
  - **CAN B** is the ESP32-S3's TWAI controller (TX 7, RX 6).
  - Each channel has an isolated transceiver (Mornsun TD501MCANFD), and **each channel has a fixed 120 Ω terminator**.
- A 12–14 V bench power supply. The board's screw terminal takes 7–28 V.
- Optional: a relay module on GPIO4 for a hard-wired KL15 or wake line.

See [docs/WIRING.md](docs/WIRING.md) for the terminal pinout, grounding (SGND!), termination and a KOMBI-only setup.

## Quick start

### 1. Flash

Pick whichever is easiest. All three ways write the same image.

**A. Web flasher (Windows, macOS, Linux, nothing to install).** Open **[anauv.github.io/wakey](https://anauv.github.io/wakey/)** in Chrome or Edge, connect the board with USB-C and click *Install Wakey*. *Update firmware* writes only the firmware and keeps your settings and profiles.

**B. Offline flasher.** Download the zip for your OS from the [latest release](https://github.com/anauv/wakey/releases/latest) and unzip it:

| OS | Zip | Run |
|---|---|---|
| Windows 10/11 | `wakey-flasher-windows.zip` | double-click `flash.bat` |
| macOS (Apple Silicon and Intel) | `wakey-flasher-macos.zip` | double-click `flash.command` (if macOS blocks it: right-click → Open, or run `bash flash.sh` in Terminal) |
| Linux (x86-64, arm64, armv7) | `wakey-flasher-linux.zip` | `./flash.sh` |

Each zip contains Espressif's esptool for that OS and a menu: **1** full install, **2** update firmware only, **3** erase. You can also pass the mode on the command line: `flash.bat full COM5`, or `./flash.sh --update --port /dev/ttyACM0`.

If the board isn't found: hold **BOOT**, tap **RST**, release **BOOT** and run the flasher again. On Linux, add yourself to the `dialout` group for serial access.

**C. Build it yourself** with [PlatformIO](https://platformio.org/) (VS Code extension or `pip install platformio`):

```bash
git clone https://github.com/anauv/wakey.git && cd wakey
```

```bash
pio run -t upload
```

```bash
pio run -t uploadfs
```

The first command flashes the firmware. The second flashes the web UI and the profiles (the LittleFS image).

> On Apple Silicon Macs without Rosetta, `uploadfs` fails with "Bad CPU type", because PlatformIO's `mklittlefs` is x86-only. Install Rosetta with `softwareupdate --install-rosetta`, or use flasher A or B.

Later updates can also go over Wi-Fi: **Settings → Firmware update** in Wakey's web UI.

### 2. Connect

1. Power the board from 12 V, or over USB-C for a first look.
2. Join the Wi-Fi network **`Wakey-XXXX`**. The password is **`wakeybench`**.
3. Open **http://192.168.4.1**.
4. Optional: under **Settings → Wi-Fi**, let Wakey join your workshop network. You then reach it at **http://wakey.local**.

### 3. Wire and go

1. Wire it as in the diagram. **SGND A/B must go to KL31.**
2. Check that the bitrates match the profile. The UI shows a banner with an *Apply & reboot* button if they don't.
3. Power it up. Wakey **starts sending with the ignition at KL15 straight away**, so the KOMBI and head unit should wake up without touching anything. You can change this under **Settings → Power-up**: pick another ignition state, or switch sending at power-up off.

The **BOOT** button on the board toggles sending on and off. Holding it for 6 s resets all settings.

## Using it on the bench

- **Ignition tab:** the ignition buttons and every signal control in the profile. *START* cranks for `crank_ms` and then switches to *running*. After *off*, Wakey keeps sending the terminal frame for `sleep_after_s` and then goes quiet so the bus can sleep.
- **Frames tab:** every frame the profile sends, with live bytes. You can switch each frame on or off and move it to the other bus while it runs. Notes explain what each frame does.
- **Sniffer tab:**
  - The *By ID* view shows the changing bytes in orange. Click a row to see its bits and which ones have flipped since you selected it. This is a quick way to find a signal by moving a control.
  - *Record* captures to a candump log. You can download the log or save it on Wakey for replay.
- **Send tab:** one-shot or periodic raw frames, diagnosis (read the VIN from all modules, or send your own read request), and the A↔B self test.
  - Example: set a check-control message by sending the CAS service frame. Use ID `5C0`, data `40 4D 00 29 FF FF FF FF` (CC-ID 77 = seatbelt), on bus A (K-CAN2), or on bus B if you have no ZGW. Use `…28…` instead of `…29…` to clear it. Send one CC-ID at a time.
- **Replay tab:** upload or pick a `.log` file and replay it. A capture from a real car with the ignition on is often the fastest way to bring a stubborn module to life. Turn on *skip simulated IDs* so Wakey's own frames don't clash with the log.
- **Profile tab:** load, edit, validate and save profiles on the board.
- **Settings tab:** bus names, bitrates and listen-only mode; the MCP2518FD clock (40 MHz on V1.0); Wi-Fi; power-up behaviour (by default it sends with KL15 as soon as it's powered); and firmware updates.

## Develop without hardware

```bash
pip install aiohttp
```

```bash
python3 tools/mock_server.py
```

The second command serves the real web UI at http://localhost:8080 against a simulated board.

To check a profile and print the exact bytes it produces:

```bash
python3 tools/wakey_profile.py data/profiles/bmw-f-zgw-bench.json --set terminal=kl15 speed=50 --frames 3
```

`tools/wakey_profile.py` uses the same frame-building logic as the firmware. CI runs it on every profile.

## Project layout

```
src/            firmware (Arduino on ESP32-S3, PlatformIO)
  canbus.*      MCP2518FD + TWAI drivers, RX tasks, sniffer queue
  engine.*      profile parser, frame builder, scheduler, replay, self test
  web.*         REST API, WebSocket stream, OTA
data/www/       web UI (plain HTML/CSS/JS, served from LittleFS)
data/profiles/  vehicle profiles (JSON)
hardware/       wiring diagram
docs/           wiring, profile format, API
tools/          offline profile checker, mock server, flasher packaging
flasher/        flash scripts (Windows/macOS/Linux) and the web flasher page
```

## Safety and disclaimer

This is a bench tool. Do not connect it to a car you drive. Frames that move distance counters (E-series 0x1A6, F-series 0x2BB) can **permanently** advance a KOMBI's odometer. Wakey's profiles do not send 0x2BB, and the E-series speed frame says so in its note. You use it at your own risk. BMW is a trademark of BMW AG. This project is not affiliated with or endorsed by BMW or LilyGO.

## License

MIT. See [LICENSE](LICENSE).
