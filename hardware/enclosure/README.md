# UsbAmpControl Rev 2.3 — 3D-Printable Enclosure (Bambu Lab P2S / PC FR)

Parametric 3-part sealed enclosure designed in **SolidCraft** for the **UsbAmpControl Rev 2.3** (`130.0 × 85.0 × 1.6 mm`) PCB, printed support-free on a **Bambu Lab P2S** (`0.4 mm` nozzle) in **Bambu Lab PC FR** (UL 94 V-0 flame-retardant polycarbonate).

## Files

| File | Description |
| :--- | :--- |
| `usb_amp_control_enclosure_p2s_pcfr.3mf` | Ready-to-slice Bambu Studio project (`Bambu Lab P2S 0.4 nozzle`, `0.20mm Standard @BBL P2S`, `Bambu PC FR`, 4 walls, 5 top/bottom layers, 25% gyroid infill, `arachne`, `enable_support=0`, outer brim, all 3 parts laid flat on Plate 1) |
| `usb_amp_control_enclosure.sc` | Native parametric SolidCraft CAD source |
| `usb_amp_control_enclosure.step` | Assembled 3-body STEP export (`Base`, `Lid`, `IEC_Panel`) |
| `usb_amp_control_base.step` | Print-oriented STEP laid flat on bottom face (`Z = 0..46.0 mm`) |
| `usb_amp_control_lid.step` | Print-oriented STEP laid upside-down on top face (`Z = 0..34.0 mm`, HV/LV barrier & lip facing up) |
| `usb_amp_control_iec_panel.step` | Print-oriented STEP laid flat on inner face (`Z = 0..4.4 mm`, `1.40 mm` snap-in lip flat on bed, `3.00 mm` flush bezel pocket & debossed labels facing up) |

## Key Mechanical Specs

- **External Envelope:** `160.0 × 104.0 × 49.0 mm` (`3.0 mm` outer walls/floor/lid, `R = 3.0 mm` vertical corners, `1.0 mm` top & bottom 45° perimeter chamfers).
- **Heat-Set Inserts (`10×`):** Ruthex `RX-M3x5.7` / CNC Kitchen `M3 Standard` (`M3 × 5.7 mm`, `OD 4.6 mm`) in `Ø4.0 × 7.0 mm` blind pilot holes (`4×` PCB standoffs at `122.0 × 77.0 mm` with `4.0 mm` unbroken `PC FR` floor below inserts; `6×` lid bosses including two 45° support-free wall-corbel bosses along the front wall).
- **Port & Component Features:**
  - **Left (`IEC_Panel`, slide-in, `4.40 mm` thick):** Horizontal `55.2 × 32.5 mm` snap-in cutout for `TC-10088388` (Rich Bay `R-3014G21(B07)`) with an exact **`1.40 mm`** (`≤ 1.5 mm` max) snap-in lip behind a **`58.6 × 35.4 × 3.00 mm` flush outer bezel pocket**, `19.2 mm` open space ahead of the PCB left edge (`37.2–43.2 mm` to `J4`–`J7`), and debossed `230V AC` / `MAX 6.3A` legends.
  - **Right (`Base`):** `1.30 mm` local recessed panel (`61.0 × 13.6 mm` with 45° top print ramp) + `3× Ø6.4 mm` holes for `J8`–`J10` (`Lumberg 1503 17`) with debossed `TRIG 1` / `TRIG 2` / `TRIG 3` labels.
  - **Front (`Base`):** `16.5 × 9.0 mm` rounded (`R = 1.0 mm`) cutout for `J1` USB-A + `Ø5.0 mm` recessed pinhole for `SW2` (`BOOT/WIFI`) with debossed `USB HOST` / `BOOT WIFI` labels.
  - **Internal HV/LV Safety Barrier (`Lid`):** `2.4 mm` thick `PC FR` wall aligned with the PCB `HV|LV` isolation slots (`x_k = 73.0 mm`), clearing `K1` and `PS1` and extending three corridor fingers down to `2.4 mm` above the PCB top surface.
  - **Wi-Fi Antenna Keepout:** `6.55 mm` free air gap between the overhanging `ESP32-S3-WROOM-1` PCB antenna and the inner rear `PC FR` wall.

## Assembly Sequence

1. **Print:** Slice `usb_amp_control_enclosure_p2s_pcfr.3mf` in Bambu Studio with dry **Bambu PC FR** (`80 °C` 8 h prior drying recommended) on a clean Engineering/High-Temp/Textured PEI plate (`100–110 °C` bed, closed chamber, outer brim enabled). Remove the outer brim cleanly after cooling.
2. **Heat-Set Inserts (`10×`):** Press `10×` `M3 × 5.7 mm` brass inserts flush into the `4×` PCB standoffs and `6×` lid bosses (`~280–300 °C` soldering iron tip for `PC FR`).
3. **Wire Mains Module:** Snap `TC-10088388` horizontally into `IEC_Panel` from the outer (`230V AC`) face and terminate the `4×` `1.5 mm²` Brown (`L`) / Blue (`N`) leads: crimp positive-locking insulated `TE Ultra-Pod` `4.8 × 0.8 mm` receptacles on the PCB ends (`J4`–`J7`, and optionally on the `4.8 mm` `C14` inlet tabs), and mechanically hook, solder, and fully insulate with `600 V` heat-shrink tubing on the `3.0 mm` `C13` outlet solder lugs (or all 4 IEC lugs).
4. **Install PCB:** Unscrew the `3×` knurled M6 nuts from `J8`–`J10`, insert the Rev 2.3 PCB right-edge-first through the `3× Ø6.4 mm` holes on the right wall, drop it onto the `4×` standoffs, fasten with `4× M3 × 6 mm` stainless steel screws (`ISO 7380-1` / `DIN 7985`), and thread the `3×` knurled nuts back onto `J8`–`J10` externally.
5. **Connect & Slide In `IEC_Panel`:** Plug the `4×` `TE Ultra-Pod` receptacles onto `J4`–`J7` (`L_IN`, `N_IN`, `L_OUT`, `N_OUT`), route the leads cleanly inside the left HV chamber, and slide `IEC_Panel` down into the left Base channel.
6. **Close Lid:** Place `Lid` onto `Base` (interlocking lip engages the perimeter and locks the top of `IEC_Panel`; HV/LV barrier drops cleanly between `K1` and `PS1`) and fasten with `6× M3 × 8 mm` stainless steel countersunk screws (`DIN 7991 / ISO 10642`).

See [BOM.md](../usb_amp_control_pcb/BOM.md) Section 2 for the complete enclosure & fastener bill of materials.
