# UsbAmpControl Rev 2.4 — 3D-Printable Enclosure (Bambu Lab P2S / PC FR)

Compact parametric 4-part sealed enclosure designed in **SolidCraft** for the **UsbAmpControl Rev 2.4** (`100.0 × 72.0 × 1.6 mm`, 4-layer) PCB, printed support-free on a **Bambu Lab P2S** (`0.4 mm` nozzle) in **Bambu Lab PC FR** (UL 94 V-0 flame-retardant polycarbonate).

## Files

| File | Description |
| :--- | :--- |
| `usb_amp_control_enclosure_p2s_pcfr.3mf` | Ready-to-slice Bambu Studio project (`Bambu Lab P2S 0.4 nozzle`, `0.20mm Standard @BBL P2S`, `Bambu PC FR`, 4 walls, 5 top/bottom layers, 25% gyroid infill, `arachne`, `enable_support=0`, outer brim, all 4 parts laid flat on Plate 1) |
| `usb_amp_control_enclosure.sc` | Native parametric SolidCraft CAD source |
| `usb_amp_control_enclosure.step` | Assembled 4-body STEP export (`Base`, `Lid`, `IEC_Panel`, `Button_Cap`) |
| `usb_amp_control_base.step` | Print-oriented STEP laid flat on bottom face (`Z = 0..43.0 mm`) |
| `usb_amp_control_lid.step` | Print-oriented STEP laid upside-down on top face (`Z = 0..32.0 mm`, HV/LV barrier & lip facing up) |
| `usb_amp_control_iec_panel.step` | Print-oriented STEP laid flat on inner face (`Z = 0..4.4 mm`, `1.40 mm` snap-in lip flat on bed, `3.00 mm` flush bezel pocket & debossed labels facing up) |
| `usb_amp_control_button_cap.step` | Print-oriented STEP laid flat on front face (`Z = 0..1.9 mm`, `Ø5.20 mm` flush shaft flaring at `45°` to `Ø6.80 mm` captive flange) |

## Key Mechanical Specs

- **External Envelope:** **`134.0 × 88.0 × 46.0 mm`** (`3.0 mm` outer walls/floor/lid, `R = 3.0 mm` vertical corners, `1.0 mm` top & bottom 45° perimeter chamfers; `33.5%` smaller external volume than the Rev 2.3 `160 × 104 × 49 mm` enclosure).
- **Heat-Set Inserts (`8×`):** Ruthex `RX-M3x5.7` / CNC Kitchen `M3 Standard` (`M3 × 5.7 mm`, `OD 4.6 mm`) in `Ø4.0 × 7.0 mm` blind pilot holes:
  - `4×` in `Ø8.0 mm` PCB standoffs (`7.0 mm` tall, `92.0 × 64.0 mm` pattern matching `H1`–`H4`, with `3.0 mm` unbroken `PC FR` floor beneath inserts and `31.4 mm` internal vertical headroom above the top PCB surface).
  - `4×` in corner lid bosses (`NW`, `SW`, `NE` full-height + `SE` 45° support-free front wall-corbel boss centered between `SW2` and `H4`, leaving `H4` unobstructed from above).
- **Port & Component Features:**
  - **Left (`IEC_Panel`, slide-in, `4.40 mm` thick):** Horizontal `55.2 × 32.5 mm` snap-in cutout for `TC-10088388` (Rich Bay `R-3014G21(B07)`) with an exact **`1.40 mm`** (`≤ 1.5 mm` max) snap-in lip behind a **`58.6 × 35.4 × 3.00 mm` flush outer bezel pocket**, **`24.6 mm`** from inside of bezel to PCB left edge (`36.6 mm` from inside of bezel to `J4`/`J5` Faston centerlines), and vertical debossed `230V AC` / `MAX 6.3A` legends.
  - **Right (`Base`):** `1.30 mm` local recessed panel (`45.0 × 13.6 mm` with 45° top print ramp) + `3× Ø6.4 mm` holes at `14.8 mm` vertical pitch (`J8`–`J10`, `Lumberg 1503 17`) with debossed `TRIG` / `3 2 1` labels.
  - **Front (`Base` + `Button_Cap`):** `16.5 × 9.0 mm` rounded (`R = 1.0 mm`) cutout for `J1` USB-A + `Ø5.60 mm` bore with a `45°` internal captive seat (`Ø7.80 mm`) holding the flush `Button_Cap` (`Ø5.20 / Ø6.80 mm`, `1.90 mm` long, `0.10 mm` pre-travel clearance to `SW2` plunger tip) with debossed `USB HOST` / `BOOT WIFI` labels.
  - **Internal HV/LV Safety Barrier (`Lid`):** `2.4 mm` thick segmented `PC FR` wall aligned with the Rev 2.4 PCB `HV|LV` isolation slots (`x_k = 61.0 mm`), spanning continuously above `K1`/`PS1` (`Z = 29.0..43.0 mm`) with three corridor fingers dropping to `Z = 14.0 mm` (`2.4 mm` above PCB top; north of `K1`, inside the `4.6 mm` `K1`–`PS1` gap, and south of `PS1` between `RV1`/`F1` and `U4`/`L1`/`C13`).
  - **Wi-Fi Antenna Keepout:** `9.8 mm` rear clearance behind the PCB north edge (`3.55 mm` free air past the `6.25 mm` overhanging `ESP32-S3-WROOM-1` PCB antenna to the inner `PC FR` rear wall).

## Assembly Sequence

1. **Print:** Slice `usb_amp_control_enclosure_p2s_pcfr.3mf` in Bambu Studio with dry **Bambu PC FR** (`80 °C` 8 h prior drying recommended) on a clean Engineering/High-Temp/Textured PEI plate (`100–110 °C` bed, closed chamber, outer brim enabled). Remove the outer brim cleanly after cooling.
2. **Heat-Set Inserts (`8×`):** Press `8×` `M3 × 5.7 mm` brass inserts flush into the `4×` PCB standoffs and `4×` corner lid bosses (`~280–300 °C` soldering iron tip for `PC FR`).
3. **Wire Mains Module:** Snap `TC-10088388` horizontally into `IEC_Panel` from the outer (`230V AC`) face so the `3.0 mm` bezel seats flush in the `58.6 × 35.4 × 3.0 mm` pocket. Hook-and-solder + insulate (`600 V` heat-shrink) the `3.0 mm` `C13` outlet solder lugs (and optionally the `C14` inlet tabs, or use `TE Ultra-Pod` disconnects) with `1.5 mm²` Brown (`L`) / Blue (`N`) wire, and crimp positive-locking insulated `TE Ultra-Pod` `4.8 × 0.8 mm` receptacles onto the PCB ends.
4. **Install `Button_Cap` & PCB:** Drop `Button_Cap` (narrow `Ø5.20 mm` end first) into the `SW2` seat on the inside of the front wall so it sits flush with the outer face. Unscrew the `3×` knurled M6 nuts from `J8`–`J10`, insert the Rev 2.4 PCB right-edge-first through the `3× Ø6.4 mm` holes on the right wall (capturing `Button_Cap` cleanly against `SW2`'s plunger), drop it onto the `4×` standoffs, fasten with `4× M3 × 6 mm` stainless steel screws (`ISO 7380-1` / `DIN 7985`), and thread the `3×` knurled nuts back onto `J8`–`J10` externally.
5. **Connect & Slide In `IEC_Panel`:** Plug the `4×` `TE Ultra-Pod` receptacles onto `J4`–`J7` (`L_IN`, `N_IN`, `L_OUT`, `N_OUT`), route the leads cleanly inside the left HV chamber, and slide `IEC_Panel` down into the left Base channel.
6. **Close Lid:** Place `Lid` onto `Base` (interlocking lip engages the perimeter and locks the top of `IEC_Panel`; segmented HV/LV barrier drops cleanly around `K1` and `PS1`) and fasten with `4× M3 × 8 mm` stainless steel countersunk screws (`DIN 7991 / ISO 10642`).

See [BOM.md](../usb_amp_control_pcb/BOM.md) Section 2 for the complete enclosure & fastener bill of materials.
