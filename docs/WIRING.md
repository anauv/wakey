# Wiring Wakey to a BMW bench

![Bench wiring](../hardware/wiring.svg)

## The board: LilyGO T-2CAN-FD V1.0

| What | Detail |
|---|---|
| MCU | ESP32-S3-WROOM-1U, 16 MB flash, 8 MB OPI PSRAM, U.FL antenna connector |
| CAN A | MCP2518FD on SPI. CS GPIO10, SCK 12, MOSI 11, MISO 13, INT# GPIO8, 40 MHz crystal |
| CAN B | ESP32-S3 TWAI controller. TX GPIO7, RX GPIO6. Classic CAN only |
| Transceivers | Mornsun TD501MCANFD, **isolated** with a built-in isolated DC/DC. One per channel |
| Termination | **120 Ω fixed** on each channel: RZ2 on A, RZ1 on B in LilyGO's schematic |
| Protection | PTC fuses in CANH and CANL, TVS diodes, and a common-mode choke per channel |
| Power | 2-pin screw terminal. SS24 reverse-polarity diode, then an SY8303 buck to 5 V. 7–28 V is fine. USB-C also powers it |
| DIP switch | Connects GPIO3 to the MCP2518FD's INT1 pin. Wakey doesn't use it, so leave it as delivered |
| Spare GPIOs for relays | 4, 5, 14, 15, 16, 17, 18, 21, 38–42 on the 2×13 header |

Pin data comes from LilyGO's `pin_config.h` and the *T-2Can-Fd_V1.0* schematic in [Xinyuan-LilyGO/T-2Can](https://github.com/Xinyuan-LilyGO/T-2Can).

### CAN terminal pinout (each channel)

| Silkscreen | Connect to |
|---|---|
| `CANH` | CAN-High |
| `CANL` | CAN-Low |
| `SGND` | **KL31 (bench ground). Required.** This is the isolated CAN-side ground (the transceiver's CANG). Without it the bus has no common reference. |
| `DGND` | Optional. This is the protection/shield ground (the TVS return), joined to SGND through 1 MΩ ∥ 1 nF/2 kV. Connect it to chassis or a cable shield if you have one. Otherwise leave it open. |

## Which bus goes where

### F-series with a ZGW (F01/F02, F07, F10/F11, F12/F13, F25/F26…): profile `bmw-f-zgw-bench`

| Bus | Speed | What is on it | Connect Wakey |
|---|---|---|---|
| **K-CAN2** | 500 kbit/s, high-speed | **CAS4**, FRM, JBE, FZD, and the head unit: **NBT, NBT EVO, and the F20/F30 CIC**. Terminated in the ZGW and JBE | **Bus A** |
| **PT-CAN** | 500 kbit/s, high-speed | **KOMBI**, DME, DSC, EGS. Terminated in the KOMBI and EMF | **Bus B** |
| K-CAN | 100 kbit/s, **fault-tolerant** | **F10 CIC** and comfort modules | leave it to the ZGW |

On the bench, Wakey replaces the CAS on K-CAN2. An NBT, NBT EVO or F20/F30 CIC sits on that same K-CAN2 bus, so it sees the CAS frames directly. The ZGW gateways 0x12F (terminal status) to PT-CAN, and to K-CAN for an F10 CIC, just as in the car. The engine and chassis signals (speed, rpm, temperatures, gear, ABS/EPS/airbag alive frames) go straight onto PT-CAN, where the KOMBI sits.

If a frame needs to be on the other bus, open the **Frames** tab and switch that frame's bus while it runs.

Not sure which bus your head unit uses? Sniff it in listen-only mode first. K-CAN2 runs at 500 kbit/s and K-CAN at 100 kbit/s.

### F-series KOMBI without a ZGW: profile `bmw-f-kombi-direct`

Everything goes onto **bus B = PT-CAN at 500 kbit/s**.

- An F10/F30 KOMBI also needs **+12 V on its wake input**. Wire it to KL30, or to the relay on GPIO4, which this profile switches on in radio, KL15, start and running.
- KOMBI connector pins as reported by the CarCluster project: 1/2 = +12 V, 7/8 = GND, 6 = CAN-H, 12 = CAN-L, 11 = wake. **Check this against the wiring diagram for your part number.**

### E-series (E6x/E7x/E8x/E9x with CAS3): profile `bmw-e-cas3`

| Bus | Speed | Connect Wakey |
|---|---|---|
| K-CAN | 100 kbit/s, **fault-tolerant (ISO 11898-3)** | **Bus A** |
| PT-CAN | 500 kbit/s, high-speed | Bus B (unused by the default profile) |

E-series K-CAN uses fault-tolerant transceivers (TJA1054/TJA1055) with different signal levels and per-node termination. The T-2CAN-FD has high-speed transceivers. On a short bench harness with a few modules, high-speed transceivers are known to read and drive E-series K-CAN (CarCluster and many other projects do it), but this is **not to spec**. If you see error frames, use a TJA1055-based adapter for K-CAN. The 120 Ω terminator on the board also loads a fault-tolerant bus; with more than a couple of modules, consider removing RZ2.

## Finding the wires

Use ISTA or the wiring diagrams for the exact connector and pin of each module. Typical BMW wire colours:
- K-CAN / K-CAN2: CAN-H orange/green, CAN-L orange/brown.
- PT-CAN: CAN-H blue/red, CAN-L blue/brown.

Colours vary between models and harness revisions. **Always confirm in the wiring diagram.** If you swap H and L, nothing breaks, but there is no communication.

## Termination

A high-speed CAN bus needs about **60 Ω between CAN-H and CAN-L**: two 120 Ω resistors, one at each end. Wakey adds **120 Ω on each channel**, always.

With everything **powered off**, measure CAN-H to CAN-L on the bench harness **without** Wakey connected:

| You measure | Meaning | What to do |
|---|---|---|
| ~120 Ω | One terminator on the bench | Connect Wakey. You now have ~60 Ω. ✔ |
| ~60 Ω | Already terminated at both ends | Adding Wakey gives ~40 Ω. That usually works on a short bench. If you see errors, remove the board's resistor (RZ2 for A, RZ1 for B) or tap in at the bus end instead of adding a third terminator. |
| open / several kΩ | Nothing terminates this bench | Connect Wakey (120 Ω) and add another 120 Ω at the far end. |

On a ZGW bench, the ZGW terminates K-CAN2 (with the JBE in the car) and the KOMBI terminates PT-CAN. So the result depends on which modules are on your bench.

## Grounds and power

- Feed every module's KL30 and KL31 from the same bench power supply. Fuse KL30.
- Power Wakey from the same supply through a 2 A fuse, or over USB-C.
- **Connect SGND A and SGND B to KL31.** Both CAN channels are isolated from the ESP32 side. SGND is their only reference to the car's ground. (Powering the board from the bench supply does *not* connect SGND for you.)
- Twist CAN-H with CAN-L and keep stubs short (< 30 cm at 500 kbit/s).

## Optional relay outputs (hard-wired KL15 / wake)

Most F-series modules wake over CAN. Some need a hard-wired line: the F10/F30 KOMBI wake input, older head units with a KL R or KL15 pin, or an amplifier. Profiles can drive up to several GPIOs that follow the ignition state:

```json
"outputs": [
  {"gpio": 4, "name": "KL15 relay", "on": ["kl15", "start", "running"]},
  {"gpio": 5, "name": "KL R relay", "on": ["radio", "kl15", "start", "running"], "active_low": true}
]
```

Use a relay module that switches from **3.3 V logic**. Power its coil from the board's 5 V pin, connect COM to fused KL30, and NO to the wire you want to switch. Outputs are only active while **sending is on**. Allowed GPIOs: 4, 5, 14, 15, 16, 17, 18, 21, 38, 39, 40, 41, 42.

## A↔B self test

Wire CANH A to CANH B and CANL A to CANL B, set both buses to the same bitrate and press **Send → Run self test**. Wakey sends a frame each way.
- If **both fail**:
  1. Check the loop-back wires.
  2. Check that neither bus is listen-only.
  3. If those are fine, bus A's bit timing is probably wrong. Switch **Settings → MCP2518FD clock** between 40 and 20 MHz and run the test again.
- The header shows the error state of each bus. A bus stuck in *error-passive* while nothing else is connected is normal: no other node ACKs its frames.
