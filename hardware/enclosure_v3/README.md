# UsbAmpControl Rev 3.0 — 3D-Printable Compact Enclosure (Bambu Lab P2S / PETG or ASA)

Compact parametric 3-part support-free enclosure designed in **SolidCraft** for the **UsbAmpControl Rev 3.0** (`98.0 × 56.0 × 1.6 mm`, 4-layer 5 V SELV relay-less) PCB, printed flat on a **Bambu Lab P2S** (`0.4 mm` nozzle) in **PETG** or **ASA** (recommended over PLA to withstand warm temperatures behind Hypex FusionAmp plate amplifiers).

## Files

| File | Description |
| :--- | :--- |
| `usb_amp_control_enclosure_v3_p2s_petg.3mf` | Ready-to-slice Bambu Studio project (`Bambu Lab P2S 0.4 nozzle`, `Textured PEI Plate` `70 °C`, `0.20mm Standard @BBL P2S`, `Bambu PETG HF @BBL P2S 0.4 nozzle`, 4 walls, 4 top/bottom layers, 20% gyroid infill, `arachne`, `enable_support=0`, `outer_only` brim with `≥ 20 mm` part spacing, `0.15 mm` elephant-foot compensation, all 3 parts laid flat on Plate 1) |
| `usb_amp_control_enclosure_v3.sc` | Native parametric SolidCraft CAD source |
| `usb_amp_control_enclosure_v3.step` | Assembled 3-body exact B-Rep STEP export (`Base`, `Lid`, `Button_Cap`) |
| `usb_amp_control_v3_base.step` | Print-oriented STEP laid flat on bottom face (`Z = 0..22.5 mm`) |
| `usb_amp_control_v3_lid.step` | Print-oriented STEP laid upside-down on top face (`Z = 0..5.0 mm`, `2.0 mm` interlocking lip facing up) |
| `usb_amp_control_v3_button_cap.step` | Print-oriented STEP laid flat on front face (`Z = 0..10.7 mm`, `Ø5.20 mm` flush shaft flaring at `45°` to `Ø6.80 mm` captive rear flange) |

## Key Mechanical Specs

- **External Envelope:** **`122.0 × 72.0 × 25.5 mm`** (`~224 cm³` — **59% smaller volume** than Rev 2.4's `134 × 88 × 46 mm` mains-relay enclosure; uniform `3.0 mm` walls/floor/lid, `R = 4.0 mm` vertical corners, `1.0 mm` top & bottom `45°` perimeter chamfers).
- **Zero-Overhang Printability (`enable_support=0`):** All 3 parts print flat on `Z = 0` with no supports (`4×` full-height corner lid bosses, floor-supported `SW2` West guide block, `45°` top ramp above the `J8–J10` recessed trigger panel, `45°` internal captive `Button_Cap` seat, short `≤ 14.5 mm` USB bridges).
- **Heat-Set Inserts (`8×`):** Ruthex `RX-M3x5.7` / CNC Kitchen `M3 Standard` (`M3 × 5.7 mm`, `OD 4.6 mm`) in `Ø4.0 × 7.0 mm` blind pilot holes:
  - `4×` in `Ø8.0 mm` PCB standoffs (`7.0 mm` tall, `90.0 × 48.0 mm` pattern matching `H1`–`H4`, leaving **`3.0 mm`** solid unbroken floor beneath the inserts and `8.9 mm` vertical headroom from PCB top to the `Lid` lip).
  - `4×` in symmetrical full-height corner lid bosses at `(±53.8, ±28.8) mm` (`0.80 mm` lateral air gap outside the `98.0 mm` PCB).
- **Port & Component Features (Layout B — Single-Edge Rear Cable Harness):**
  - **South (Rear) Wall — All 5 Cables Parallel (Straight Slide-In PCB Assembly):**
    - **`J3` (`USB-C` `5 V` In):** `14.5 × 8.5 mm` (`R = 3.0 mm` stadium) boot-relief cutout centered at `x = -36.0 mm`, `Z = 13.25 mm` (`2.50 mm` solid web to `J1`), with bold debossed `USB-C` legend below (`Z = 5.0 mm`).
    - **`J1` (`USB HOST`):** `16.5 × 9.0 mm` (`R = 1.0 mm`) cutout centered at `x = -18.0 mm`, `Z = 14.65 mm`, with debossed `USB HOST` legend below.
    - **`J8`–`J10` (`TRIG 1` / `TRIG 2` / `TRIG 3`):** `1.30 mm` thin recessed panel (`45.0 × 11.6 mm` with `1.70 mm` `45°` support-free top ramp) + `3× Ø6.4 mm` holes at `14.8 mm` pitch (`x = +5.5, +20.3, +35.1 mm`, `Z = 14.60 mm`) for `Lumberg 1503 17` M6 knurled nuts, with debossed `TRIG 1` / `TRIG 2` / `TRIG 3` legends below.
  - **West Wall (`BOOT / WIFI`, Cable-Free):** Floor-supported internal guide block with `Ø5.60 mm` bore + `45°` captive internal seat (`Ø7.80 mm`) holding the flush `Button_Cap` (`Ø5.20 / Ø6.80 mm`, `10.70 mm` long, `0.10 mm` pre-travel clearance to `SW2` plunger tip) and debossed `BOOT / WIFI` legend.
  - **North Wall (Front, Cable-Free):** `9.70 mm` internal clearance behind the PCB North edge (**`3.45 mm` free air** past the `6.25 mm` overhanging `ESP32-S3-WROOM-1` PCB Wi-Fi antenna).
  - **Interlocking Lid (`Lid`):** `3.0 mm` top plate with `4×` `DIN 7991 / ISO 10642` `M3` countersinks (`Ø3.4 / Ø6.4 mm`, `90°`, `1.5 mm` solid bearing wall) and `2.0 × 2.0 mm` segmented perimeter lip (`0.20 mm` radial clearance to `Base` inner walls).

## Fastener BOM (Identical Kit to Rev 2.4)

| Qty | Fastener | Purpose |
| :-: | :--- | :--- |
| `8` | `M3 × 5.7 mm` brass heat-set inserts (`OD 4.6 mm`, Ruthex `RX-M3x5.7` / CNC Kitchen) | `4×` PCB standoffs + `4×` corner lid bosses |
| `4` | `M3 × 6 mm` stainless steel pan/button/socket head screws (`DIN 7985` / `ISO 7380-1` / `DIN 912`) | Fasten Rev 3.0 PCB to `H1`–`H4` standoffs *(use bare screw heads without steel washers, especially at `H4` beside `J10.T`)* |
| `4` | `M3 × 8 mm` stainless steel countersunk screws (`DIN 7991` / `ISO 10642`) | Fasten `Lid` to `Base` corner bosses |

## Assembly Sequence

1. **Print:** Slice `usb_amp_control_enclosure_v3_p2s_petg.3mf` in Bambu Studio using **PETG** (default `Bambu PETG HF` profile included) or **ASA** (`enable_support=0`). Remove the outer brim cleanly after cooling.
2. **Heat-Set Inserts (`8×`):** Press `8×` `M3 × 5.7 mm` brass inserts flush into the `4×` PCB standoffs and `4×` corner lid bosses.
3. **Install `Button_Cap` & PCB:** Slide `Button_Cap` (narrow `Ø5.20 mm` end first) into the internal West-wall seat until flush with the outer face. Unscrew the `3×` knurled M6 nuts from `J8`–`J10`, insert the Rev 3.0 PCB South-edge-first through the `3× Ø6.4 mm` trigger holes, drop it onto the `4×` standoffs (capturing `Button_Cap` cleanly against `SW2`'s plunger), fasten with `4× M3 × 6 mm` screws (no washers), and thread the `3×` knurled nuts back onto `J8`–`J10` externally.
4. **Close Lid:** Seat `Lid` onto `Base` (interlocking lip aligns the perimeter cleanly) and fasten with `4× M3 × 8 mm` countersunk screws.

See [BOM.md](../usb_amp_control_pcb_v3/BOM.md) for the Rev 3.0 PCB bill of materials and JLCPCB ordering instructions.
