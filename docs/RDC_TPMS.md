# RDC / TPMS (tyre pressure + temperature) — F-series

On F-series (BN2010) the real per-wheel tyre **pressure and temperature values are
not broadcast** on CAN. Only the flat-tyre/run-flat *status* is broadcast (0x369
`ST_TYR`, DSC). The KOMBI/CID reads the actual values from the **RDC module over
UDS (diagnostics)**. So Wakey must act as a **UDS responder emulating the RDC**,
not broadcast a frame. This requires RDC to be coded *present* in the KOMBI and
head unit; otherwise nobody polls and the screen stays empty.

All of the below was extracted from the ISTA SGBD `rdc_01.prg` (also `rdc_03.prg`),
ECU variant `RDC_LC-01-RDC_LC` "Reifendruckkontrolle (Low Cost)", series F020 etc.
Verified on a real F30 (VIN …K672219) which carries option **2VB** (RDC).

## Addressing (BMW F-series UDS over ISO-TP)

- RDC diagnostic address: **0x20**
- Request CAN id: `0x600 + source_addr` (tester `0x6F1`, or the polling ECU e.g.
  KOMBI `0x660`). First payload byte = **target** address = `0x20`.
- Response CAN id: **0x620**. First payload byte = **requester** address (echo of
  the source, e.g. `0xF1` or `0x60`), then the ISO-TP PCI, then the UDS payload.
- Service: **0x22 ReadDataByIdentifier**. Positive response **0x62** echoes the DID.

## DIDs (jobs)

| Job | DID | meaning |
|-----|-----|---------|
| STATUS_MESSDATENBLOCK1_LESEN | **0xDCC1** | measurement block 1 (current values) |
| STATUS_MESSDATENBLOCK2_LESEN | 0xDCC2 | measurement block 2 |
| STATUS_MESSDATENBLOCK3_LESEN | 0xDCC3 | block 3 |
| STATUS_MESSDATENBLOCK4_LESEN | 0xDCC4 | block 4 |
| STATUS_MESSDATENBLOCK5_LESEN | 0xDCC7 | block 5 |
| STATUS_IO_RDC_LESEN (Status Abfrage) | 0xDCC5 | status |

Request example (tester → RDC, block 1): `0x6F1: 20 03 22 DC C1`
Response (RDC → tester): `0x620: F1 <ISO-TP> 62 DC C1 <data…>` (multi-frame).

## Measurement-block data layout (offsets into the data after `62 DC C1`)

Values are **big-endian**. Decoded field order and widths from the SGBD result table:

| off | field | type | enc |
|----:|-------|------|-----|
| +0  | WARNSTATUS1 | u16 | bitfield |
| +2  | BETRIEBSZUSTAND | u16 | |
| +4  | FAHRZEUGZUSTAND | u16 | |
| +6  | ZUSTANDSKENNUNG | u16 | |
| +8  | AUSSENTEMPERATUR | s8 | °C direct |
| +9  | RE0 identifier | u32 | wheel-electronics id |
| **+13** | **RE0 pressure (VL)** | **s16** | **bar = raw/1000** |
| **+15** | **RE0 temperature (VL)** | **s8** | **°C direct** |
| +16 | RE0 electronics status | u8 | |
| +17 | RE0 wheel position | u8 | 0=VL 1=VR 2=HL 3=HR |
| +18 | RE0 target pressure | s16 | bar=raw/1000 |
| +20 | RE0 target temp | s8 | °C |
| +21 | RE0 remaining life | s16 | months |
| +23 | RE1 … (same 14-byte stride) | | **pressure +27, temp +29** |
| +37 | RE2 … | | **pressure +41, temp +43** |
| +51 | RE3 … | | **pressure +55, temp +57** |

(trailing: KILOMETERSTAND u32, DATUM, SYSTEMZEIT — after the per-wheel data, do
not affect pressure/temp offsets.)

Wheel order RE0..RE3 = VL (front-left), VR, HL (rear-left), HR.

## Encoding

- **Pressure**: signed 16-bit, `bar = raw / 1000`. Range 0…6.35 bar absolute.
  - **2.5 bar → raw 2500 → bytes `09 C4`**. Invalid = −9999 → `D8 F1`.
- **Temperature**: signed 8-bit, `°C` directly. Range −40…120 °C.
  - **25 °C → `19`**. Invalid = −99 → `9D`.

## Open item (not derivable from the static SGBD)

Which block DID the KOMBI/CID actually polls at runtime, and confirmation of the
exact block boundaries, is the one thing the compiled bytecode doesn't expose
cleanly. Responding to `0xDCC1` with the layout above is the best-supported guess;
confirm by watching the real KOMBI populate the tyre screen on the bench.
