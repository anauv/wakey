# 3D-printed case for the LilyGO T-2CAN-FD

![preview](preview.png)

A closed two-part case. The tray holds the board on four corner posts; the lid
is a cover with vent slots whose side skirts slide over the tray's long walls
(friction fit — no screws, no external tabs). Each short end has a **framed
window** for the connectors: CAN screw terminals at one end, USB-C and the
power terminal at the other.

| File | What |
|---|---|
| `wakey-case-base.stl` / `.step` | the tray (print open side up, no supports) |
| `wakey-case-lid.stl` / `.step` | the cover (print top-face down, no supports) |
| `case_base.json` / `case_lid.json` | parametric SolidCraft source |

## Print

- PETG near a warm bench; PLA is fine too.
- ~0.2 mm layers, 3 walls, 20 % infill. No supports.
- The lid is a friction fit. If it's too tight or too loose, change `fit`
  (default 0.3 mm) in `case_lid.json` and reprint the lid.

## ⚠ Check the dimensions and the connector windows first

The board size is the published **T-2CAN (91 × 39 mm)** footprint — LilyGO
lists the T-2CAN-FD as "TBD". The end windows are generous and centred, so they
clear the connectors without exact positions, but **measure your board and the
connector heights before printing**. Key parameters (mm):

| Parameter | Meaning | Default |
|---|---|---|
| `L`, `W` | board length / width | 91, 39 |
| `pcbT` | PCB thickness | 1.6 |
| `gap` | clearance around the PCB | 0.8 |
| `wall` | wall thickness | 2.5 |
| `standoff` | PCB height above the floor | 4 |
| `clear` | space above the PCB for components | 16 |
| `winW` | width of each connector window | 32 |
| `winZ1`, `winZ2` | window bottom / top above the floor | 6.5, 19 |
| `fit` | lid-to-wall clearance (friction) | 0.3 |

For exact, separate port cutouts (USB-C, power terminal, each CAN block),
give the connector offsets from a corner and the windows can be made precise.

## Regenerate at other sizes

```bash
solidcraft-cli run case_base.json --param L=95 --param W=40 --out base.stl
solidcraft-cli run case_lid.json  --param L=95 --param W=40 --out lid.stl
```

Keep `L`, `W`, `gap`, `wall`, `fit` the same in both files so the lid fits the tray.
