# UsbAmpControl Rev 2.3 — Hybrid PCBA Bill of Materials & Assembly Guide

- **Project:** `usb_amp_control_pcb` (**Rev `2.3`**, KiCad `10.0.8`)
- **Board Dimensions:** **`130.0 mm × 85.0 mm`** (`x = 20.0..150.0 mm`, `y = 20.0..105.0 mm`), 2-layer FR-4 (`1.6 mm` thickness, `1.51 mm` dielectric, `1 oz` / `35 µm` Cu, Lead-Free HASL or ENIG)
- **Manufacturing Architecture (Hybrid Economic PCBA — `5 V` Primary Rail):**
  - **Factory Pre-Assembled (`F.Cu` Single-Sided Economic PCBA at JLCPCB):** All **`51` SMD components** (`23` unique LCSC feeders: **`13` `$0`-feeder Basic** + **`10` Extended**; `0` bottom-side SMD parts; `0` fine-pitch `SOT-563` parts — `≥ 0.200 mm` copper clearance everywhere with zero DRU exceptions) arrive pre-soldered from JLCPCB via `jlcpcb/{gerbers.zip, bom.csv, cpl.csv}` — including `ESP32-S3-WROOM-1-N16R8`, `LM66200DRLR` `5 V` dual ideal-diode power mux, `TLV62569DBVR` low-`I_q` (`35 µA` typ PFM) `5 V → 3.33 V` synchronous buck converter (`U4`, `SOT-23-5`), `TPS2553DBVR` `154–209 mA` current-limited & reverse-blocking USB Host switch (`U9`, dedicated `EN` on `GPIO 21`, `FAULT#` on `GPIO 13`), `USBLC6-2SC6` ESD protection, `J2` `2×3` `1.27 mm` shrouded `ESP-Prog-2` `PROG` header, `3× EL817S1(C)` SMD-4 optocouplers + `3.3 kΩ` `1206` derated trigger resistors + `100 nF` RF decoupling, `SS8050` relay driver with `BZT52C10` + `M7` fast-release Zener clamp (`DZ1`/`D2`), and `SW1` (`RST`) with `100 Ω` `C6` surge-limiting resistor (`R18`).
  - **Home-Soldered Through-Hole (`THT`):** **`14` large-pitch THT components** (`PS1` `Mean Well IRM-03-5`, `C1` `470 µF`, `K1` `Omron G2RL-2-ASI-DC5`, `F1` `5×20 mm` fuse holder, `RV1` thermally protected `Littelfuse TMOV14RP275E` MOV, `J4–J7` `4.8 × 0.8 mm` Faston tabs, `J8–J10` `3.5 mm` trigger jacks, `J1` horizontal USB-A host receptacle, and `SW2` recessed right-angle `BOOT/WIFI` tactile switch with grounded bracket) are soldered at home.
- **`5 V` Power Rail Budget (`PS1` `Mean Well IRM-03-5`, `5.0 V ±2.5% / 600 mA`, `3.0 W`, `< 0.075 W` no-load):**
  - **Relay `K1` (`G2RL-2-ASI-DC5`):** `80 mA` @ `5.0 V` (`0.40 W`, powered directly from `/+5V_PSU` upstream of `U8`).
  - **MCU + Wi-Fi (`U7` via `U4` `TLV62569` buck @ `~90%` eff.):** `~60 mA` avg (`~110 mA` connected Wi-Fi) / `~260 mA` brief TX burst @ `5.0 V` (`~360 mA` @ `3.33 V`).
  - **USB Host `VBUS` (`U9` `TPS2553DBVR`):** `~50–85 mA` nominal Hypex `DSP3-213` USB interface draw (hard-limited to `154–209 mA` by `R16 = 150 kΩ` and immediately **latched OFF via `GPIO 21`** upon debounced `/VBUS_FLT_N` on `GPIO 13`).
  - **Total:** `~225 mA` nominal steady-state / `~465 mA` transient peak vs **`600 mA`** continuous rating (`≥ 135 mA` peak headroom even with Wi-Fi TX + relay + USB active simultaneously; `50 ms` firmware stagger separates `K1` coil turn-on from `C7` USB `VBUS` charge).
- **Verified Safety Isolation & RF/Power Layout (Rev 2.3 Measured, `0` DRC Errors / `0` Warnings):**
  - **`230 V AC` Primary ↔ `SELV` Clearance / Creepage:** **`10.95 mm`** minimum air clearance / **`≥ 11.4 mm`** surface creepage around the `2.0 mm` CNC-milled slot — measured from `K1` normally-closed pads `12`/`22` (mains-live whenever `K1` is de-energized) to `/+5V_PSU`; exceeds IEC 62368-1 reinforced insulation (`≥ 6.5 mm` clearance / `≥ 8.0 mm` creepage).
  - **`/AC_L_IN` ↔ Top Board Edge (`y = 20.0 mm`):** **`3.05 mm`** (`≥ 3.00 mm` copper-edge margin).
  - **`230 V AC` Primary ↔ `M3` Mounting Holes:** **`8.72 mm`** (`H1`), **`9.08 mm`** (`H2`) to hole edges (use **nylon standoffs** on `H1`/`H2` HV side).
  - **`230 V AC` Line ↔ Neutral:** **`2.78 mm`** minimum clearance (at `PS1` `5.08 mm`-pitch AC pads; `≥ 2.60 mm` target).
  - **`SELV` ↔ `12 V` Trigger Primary Isolation Barrier:** **`7.75 mm`** minimum copper clearance across `U1–U3` (`SMDIP-4_W9.53mm_Clearance8mm`, `5000 Vrms` optocoupler rating); **`SW2` pads ↔ `J10` trigger pads = `12.57 mm`** (`≥ 8.0 mm`); `R4`/`R6`/`R8` (`1206`) shifted `-1.30 mm` in `Y` for **`2.20 mm`** `F.Fab` clearance to `J8`–`J10`.
  - **Dual `2.0 mm` CNC-Milled `Edge.Cuts` Creepage Slots:** Directly beneath `K1` (`x = 73.0 mm`, `y = 30.4..41.1 mm`) and `PS1` (`x = 73.0 mm`, `y = 55.4..73.6 mm`).
  - **Switched `230 V AC` Mains Routing:** **`2.8 mm` parallel traces on both `F.Cu` and `B.Cu` (`5.6 mm` total `1 oz` Cu width)** tapering cleanly to **`2.0 mm` parallel stubs (`4.0 mm` total)** into `K1` pins `11`/`21` (`5.0 mm` pitch), stitched with `HV_MAINS` vias (`2.0 mm` pad / `1.0 mm` drill) through **DPDT** relay `K1` (disconnecting both `L` and `N` for unpolarized EU Schuko safety).
  - **RF, USB & Buck Power Layout:** `ESP32-S3-WROOM-1-N16R8` PCB antenna overhangs the top LV board edge (`y < 20.0 mm`) into free air with an explicit `F.Cu`+`B.Cu` copper/via keepout rule area; USB `D−`/`D+` (`0.28 mm` wide, `71.51 mm` vs `71.04 mm`, **`0.47 mm` skew**) runs on `F.Cu` over the `B.Cu` `GND` plane with **`5` short perpendicular `B.Cu` crossings** (`/RELAY_EN`, `/VBUS_FLASH`, `+3V3`, `/+5V_PSU`, `/VBUS_USB`, plus tiny `0.35 mm` `U5.5` TVS stub), each stitched across its `B.Cu` slot with adjacent `F.Cu`-bridged `GND` stitching via pairs (more than adequate for `12 Mbit/s` Full-Speed USB); `U4` (`TLV62569DBVR`) places `C12` (`100 nF`) and `C11` (`22 µF`) directly adjacent to `U4.4 (VIN)` with twin `GND` vias, zero-via `F.Cu` switch pour into `L1` (`2.2 µH`), and `44.2 µF` total `+3V3` capacitance (`C13` + `C3` `2× 22 µF` + `C5` + `C4` `2× 100 nF`, dead-center in TI Table 4 stability window) with `C21` (`10 pF`) feed-forward across `R14`.

---

## 1A. Factory Pre-Assembled `F.Cu` SMT Parts (`jlcpcb/bom.csv` & `jlcpcb/cpl.csv` — `51` Placements, `23` Feeders: `13` Basic + `10` Extended)

| Ref | Qty | Value / Comment | KiCad Footprint | Manufacturer & MPN | LCSC Part # | JLCPCB Tier | Circuit Function |
| :--- | :-: | :--- | :--- | :--- | :---: | :---: | :--- |
| `U7` | 1 | `ESP32-S3-WROOM-1-N16R8` | `usb_amp_control_local:ESP32-S3-WROOM-1_Edge` | Espressif `ESP32-S3-WROOM-1-N16R8` (`16 MB` Flash, `8 MB` Octal PSRAM) | **`C2913202`** | Extended | Wi-Fi + Native USB-OTG Host MCU (`IO35–37` & `IO3/45/46` strictly `NC`; `IO13` = `/VBUS_FLT_N`, `IO21` = `/VBUS_EN`) |
| `U8` | 1 | `LM66200DRLR` | `Package_TO_SOT_SMD:SOT-583-8` | Texas Instruments `LM66200DRLR` (`1.6–5.5 V`, `2.5 A`, `40 mΩ` Dual Ideal Diode) | **`C3235556`** | Extended | Automatic `5 V` power mux (`VIN1 = /+5V_PSU`, `VIN2 = /VBUS_FLASH` → `/+5V_SYS`; true reverse-current blocking) |
| `U4` | 1 | `TLV62569DBVR` | `Package_TO_SOT_SMD:SOT-23-5` | Texas Instruments `TLV62569DBVR` (`2.5–5.5 V` in, `2 A`, `1.5 MHz`, `35 µA` typ `I_q` PFM Sync Buck) | **`C141836`** | Extended | Primary `/+5V_SYS → +3V3` (`3.327 V`) system buck regulator (serves both mains & bench-flashing power; eliminates `U6` LDO & `SOT-563`) |
| `L1` | 1 | `2.2uH_4.5A` | `Inductor_SMD:L_Changjiang_FXL0420` | Cjiang `FXL0420-2R2-M` (`2.2 µH ±20%`, `Isat = 5.0 A`, `Irms = 4.5 A`, `35 mΩ` shielded alloy) | **`C167206`** | Extended | TI Table 4 (`++` recommended) shielded buck inductor for `U4` |
| `U9` | 1 | `TPS2553DBVR` | `Package_TO_SOT_SMD:SOT-23-6` | Texas Instruments `TPS2553DBVR` (Adjustable Current-Limit Switch, Active-High `EN`, Reverse-Blocking) | **`C55266`** | Extended | `154–209 mA` (`179 mA` typ via `R16 = 150 kΩ`) USB Host `VBUS` switch fed from `/+5V_PSU`; `EN` → `GPIO 21`, `FAULT#` → `GPIO 13` |
| `U5` | 1 | `USBLC6-2SC6` | `Package_TO_SOT_SMD:SOT-23-6` | STMicroelectronics `USBLC6-2SC6` | **`C7519`** | **Basic** | Low-capacitance flow-through ESD protection on `USB_D+`, `USB_D-`, and `VBUS_USB` |
| `J2` | 1 | `ESP-Prog-2_DC3-6P` | `usb_amp_control_local:IDC-Header_2x03_P1.27mm_Vertical_SMD_DC3-6P` | hanxia `HX JN1.27-2x3 TP H4.9` (`2×3` `1.27 mm` Shrouded Keyed SMD Box Header) | **`C42372553`** | Extended | Direct `ESP-Prog-2` `PROG` ribbon header (`1=EN, 2=VDD/5V, 3=TXD, 4=GND, 5=RXD, 6=IO0`; keying notch South on odd-pin wall beside pin 3) |
| `U1`, `U2`, `U3` | 3 | `EL817S1(C)(TU)-F` | `Package_DIP:SMDIP-4_W9.53mm_Clearance8mm` | Everlight `EL817S1(C)(TU)-F` (`SMD-4` gull-wing, `5000 Vrms`, CTR **`200–400%`**) | **`C2912100`** *(alt `C106900`)* | Extended | Galvanically isolated `12 V` trigger optocouplers (`-> GPIO 1, 2, 42`) |
| `SW1` | 1 | `TS-1187A` (`RST`) | `Button_Switch_SMD:SW_Push_1P1T_XKB_TS-1187A` | XKB `TS-1187A-B-A-B` (`5.1 × 5.1 × 1.5 mm` SMD tactile) | **`C318884`** | Extended | Internal `EN` hardware reset pushbutton (through `R18 = 100 Ω` surge limiter) |
| `Q1` | 1 | `SS8050` | `Package_TO_SOT_SMD:SOT-23` | CJ `SS8050` (`V_CEO = 25 V`, `V_CBO = 40 V`, `I_C = 1.5 A` NPN, `1=B, 2=E, 3=C`) | **`C2150`** | **Basic** | Low-side `80 mA` relay coil driver (`GPIO 14`; `V_CE_peak ≈ 15.9 V < 25 V` `V_CEO`) |
| `D2` | 1 | `M7` | `Diode_SMD:D_SMA` | MDD `M7` (`1000 V / 1 A` rectifier, `SMA`) | **`C95872`** | **Basic** | Flyback blocking diode in series (cathode-to-cathode) with `DZ1` across `K1` coil |
| `DZ1` | 1 | `BZT52C10` | `Diode_SMD:D_SOD-123` | JSCJ `BZT52C10` (`10 V`, `500 mW` Zener diode, `SOD-123`) | **`C2103`** | Extended | Fast-release Zener clamp (`V_clamp ≈ 10.75 V`) paired cathode-to-cathode with `D2` across `K1` coil to minimize AC contact arcing on turn-off |
| `D3`, `D4`, `D5` | 3 | `1N4148WS` | `Diode_SMD:D_SOD-323` | CJ `1N4148WS` (`75 V / 150 mA`, `SOD-323`) | **`C2128`** | **Basic** | Reverse-polarity protection across `U1–U3` optocoupler input LEDs |
| `C3, C7, C11, C13, C15, C16` | 6 | `22uF` (`25 V X5R 1206`) | `Capacitor_SMD:C_1206_3216Metric` | Samsung `CL31A226KAHNNNE` (`22 µF`, `25 V`, `X5R`, `1206`) | **`C12891`** | **Basic** | Low-derating bulk MLCC bank (`C15`/`C16` `/+5V_PSU`; `C11` `U4` input; `C13`/`C3` `+3V3` buck/MCU; `C7` `VBUS_USB` — dedicated self-powered host port) |
| `C2, C4, C5, C8, C12, C18–C20` | 8 | `100nF` (`100 V X7R 0805`) | `Capacitor_SMD:C_0805_2012Metric` | Samsung **`CL21B104KCFNNNE`** (`100 nF`, **`100 V`**, `X7R`, `0805`) | **`C28233`** | **Basic** | Local HF decoupling (`PS1`, `U7`, `U4` `VIN`/`VOUT`, `J1`) + `1 ms` RC RF filter (`C18–C20`) on `TRIG_P1_N..P3_N` |
| `C6, C9, C22` | 3 | `1uF` (`50 V X7R 0805`) | `Capacitor_SMD:C_0805_2012Metric` | Samsung `CL21B105KBFNNNE` (`1 µF`, `50 V`, `X7R`, `0805`) | **`C28323`** | **Basic** | `C6`: `ESP32-S3` `EN` POR delay (`R10 = 10 kΩ`); `C9`: `J2.2` `/VBUS_FLASH` decoupling (limits `ESP-Prog-2` plug-in inrush); `C22`: `U8` `/+5V_SYS` output cap |
| `C21` | 1 | `10pF` (`50 V C0G 0805`) | `Capacitor_SMD:C_0805_2012Metric` | Samsung `CL21C100JBANNNC` (`10 pF`, `50 V`, `C0G/NP0`, `0805`) | **`C1785`** | **Basic** | `U4` (`TLV62569`) feed-forward phase-lead capacitor across `R14` (`f_z ≈ 106 kHz`) |
| `R2, R5, R7, R9–R11, R17, R19` | 8 | `10k` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F1002T5E` (`10 kΩ ±1%`, `1/8 W`) | **`C17414`** | **Basic** | `R2` `RELAY_EN` pull-down; `R19` `VBUS_EN` pull-down; `R5/7/9` trigger pull-ups; `R10` `EN`, `R11` `IO0`, and `R17` `U9.FAULT#` pull-ups |
| `R4, R6, R8` | 3 | `3.3k_1/4W` (`1% 1206`) | `Resistor_SMD:R_1206_3216Metric` | FH `RS-06K3301FT` (`3.3 kΩ ±1%`, **`1/4 W` `1206`**) | **`C140029`** | Extended | Derated `12 V` trigger LED current limiters (`~157 mW` @ `+24 V`, `~165 mW` @ `−24 V`, `> 1 mA` LED @ `5 V`) |
| `R14, R16` | 2 | `150k` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F1503T5E` (`150 kΩ ±1%`, `1/8 W`) | **`C17470`** | **Basic** | `R14`: `U4` upper FB divider (`VOUT = 3.327 V`); `R16`: `U9` (`TPS2553`) `ILIM` set (`154–209 mA`) |
| `R15` | 1 | `33k` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F3302T5E` (`33 kΩ ±1%`, `1/8 W`) | **`C17633`** | **Basic** | `TLV62569DBVR` lower feedback divider (`FB → GND`, `0.6 × (1 + 150/33) = 3.327 V`, `18 µA`) |
| `R18` | 1 | `100R` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F1000T5E` (`100 Ω ±1%`, `1/8 W`) | **`C17408`** | **Basic** | `SW1` / `J2.1` reset contact surge limiter in series with `C6` (`1 µF` → `33 mA` max discharge) |
| `R1` | 1 | `470R` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F4700T5E` (`470 Ω ±1%`, `1/8 W`) | **`C17710`** | **Basic** | `GPIO 14` → `Q1` (`SS8050`) base drive (`~5.3 mA` into deep saturation for `80 mA` `K1` coil) |
| `FID1`, `FID2` | 2 | *(Optical Fiducials)* | `Fiducial:Fiducial_1mm_Mask2mm` | Bare copper optical alignment marks on `F.Cu` | — | — | Excluded from BOM & CPL (`in_bom = no`, `exclude_from_pos_files = yes`) |

---

## 1B. Home-Soldered Through-Hole (`THT`) Parts (`exclude_from_pos_files = True` — Skipped by JLCPCB PCBA)

| Ref | Qty | Value / Function | KiCad Footprint | Recommended Part / MPN | Key Rating / Notes |
| :--- | :-: | :--- | :--- | :--- | :--- |
| `PS1` | 1 | `IRM-03-5` Isolated AC/DC PSU | `usb_amp_control_local:Converter_ACDC_MeanWell_IRM-03-xx_THT_D1.0mm` | **Mean Well `IRM-03-5`** | `85–305 V AC` in → `5.0 V DC ±2.5% / 600 mA` (`3 W`) SELV, built-in EN55032 Class B EMI filter, `< 0.075 W` no-load (`1.00 mm` AC / `0.95 mm` DC drills) |
| `C1` | 1 | `470 µF / 10 V` Radial Electrolytic Cap | `Capacitor_THT:CP_Radial_D8.0mm_P3.50mm` | Panasonic `EEU-FR1A471` (`8 mm` dia, `3.5 mm` pitch, `105 °C` low-ESR) | Bulk `5 V` reservoir right next to `PS1` buffering `80 mA` relay step & Wi-Fi TX bursts |
| `K1` | 1 | `Omron G2RL-2-ASI-DC5` Power Relay (`DPDT`, **`AgSnIn` Anti-Weld**) | `Relay_THT:Relay_DPDT_Omron_G2RL-2` | **Omron `G2RL-2-ASI-DC5`** *(alt: TE/Schrack `RT423005` `AgSnO2` `80 mA`; Finder `40.52.9.005.4000` `AgSnO2` `130 mA` — reduces `PS1` peak margin by `50 mA`)* | **`5 V DC` coil** (`80 mA`, `62.5 Ω`, `400 mW`), `8 A / 250 V AC` DPDT, **`AgSnIn` high-inrush anti-weld contacts** + `DZ1`/`D2` `10.75 V` Zener fast-release clamp; firmware enforces **`45 s`** SMPS NTC off-cooldown |
| `J4`, `J5`, `J6`, `J7` | 4 | **`4.8 × 0.8 mm`** Vertical PCB Faston Tab (`L_IN`, `N_IN`, `L_OUT`, `N_OUT`) | `usb_amp_control_local:Faston_Tab_4.8x0.8mm_Vertical_Keystone_1212` | **TE `1-726388-2`** (Conrad **`#808197`**) / **Keystone `1212`** / **Vogt `382508.68`** | **`0.187" × 0.032"` (`4.75/4.8 × 0.81 mm`)** dual-leg (`5.08 mm` pitch, `1.40 mm` drill) vertical male spade tab |
| `F1` | 1 | `5×20 mm` PCB Fuse Holder + Fuse | `Fuse:Fuseholder_Cylinder-5x20mm_Schurter_0031_8201_Horizontal_Open` | Schurter `0031.8201` (+ cover `0853.0551`) + **`T1AH250V`** HBC ceramic fuse | Dedicated `1 A` time-lag high-breaking-capacity (`1500 A`) `250 V AC` ceramic fuse protecting the `3 W` `IRM-03-5` + `RV1` branch |
| `RV1` | 1 | `275 V AC` **Thermally Protected** Varistor (`TMOV`) | `usb_amp_control_local:RV_Disc_Littelfuse_TMOV14RP275E_P7.5mm_D1.2mm` | **Littelfuse `TMOV14RP275E`** *(or pre-crimped inline **`TMOV14RP275EL2T7`**)* | `275 V AC` continuous surge clamp with integrated thermal disconnect directly downstream of `F1` (`17.0 × 9.5 mm` body, `7.5 mm` pitch, `1.20 mm` drills; `2.74 mm` gap to `PS1`, `2.75 mm` gap to `F1` cover; gently align leads inline if using bulk `RP275E`) |
| `J8`, `J9`, `J10` | 3 | `3.5 mm` Threaded Panel/PCB Trigger Jack + Nut | `usb_amp_control_local:Jack_3.5mm_Lumberg_1503_09_Horizontal` | **Lumberg `1503 09`** (Conrad **`#738813`**, flush at right PCB edge with `3.5 mm` overhanging `M6` threaded collar & `Ø8.00 × 2.00 mm` knurled nut) | `5` slotted PTH lugs; `Tip` (`Pin 3`) = `+12 V` Trigger (`5–24 V` safe), `Sleeve` (`Pin 1`) = Isolated Return. **Bench-confirmed: metal bushing is electrically continuous with Sleeve** — non-conductive enclosure mandatory; size local enclosure wall **`1.0–1.5 mm`** with **`≥ Ø8.5–9.0 mm`** nut clearance |
| `J1` | 1 | Horizontal USB-A Host Receptacle | `usb_amp_control_local:USB_A_JingExtension_902-131A1011D10100_Horizontal` | **Jing Extension `902-131A1011D10100`** (LCSC **`C2345`**) | Dedicated USB-OTG Host port (`VBUS` via `U9` `154–209 mA` + `GPIO 21` latched shutoff & power-cycle; `D−`/`D+` via `U5` ESD); front mouth sits `+1.00 mm` proud of bottom PCB edge (`y = 105.0 mm`), `2.00 mm` inside `3.0 mm` enclosure outer wall |
| `SW2` | 1 | Right-Angle Recessed `BOOT/WIFI` Pushbutton | `usb_amp_control_local:SW_Push_RightAngle_GSwitch_GT-TC101A-H055-L1` | **G-Switch `GT-TC101A-H055-L1`** (LCSC **`C19725386`**) | `GPIO 0` Eco-Sleep wake (short press) & `5 s` Wi-Fi credential reset; grounded metal bracket (pins `3 & 4` → `GND`); real plunger tip at `y = 106.20 ± 0.2 mm` (`+1.20 mm` proud of PCB edge → **`1.80 ± 0.2 mm` recessed** behind outer face of `3.0 mm` front wall) |
| `H1`–`H4` | 4 | `M3` Non-Plated Mounting Holes | `MountingHole:MountingHole_3.2mm_M3` | `M3` standoffs (`122.0 × 77.0 mm` hole pattern; **nylon on `H1`/`H2` HV side**) | `(24.0, 24.0)`, `(24.0, 101.0)`, `(146.0, 24.0)`, `(146.0, 101.0) mm` (`3.20 mm` NPTH) |

---

## 2. Non-Conductive Enclosure, Mains Inlet/Outlet & Wiring (`4.8 × 0.8 mm` Faston System)

> **Enclosure & Mechanical Notes:**
> - Use a **non-conductive enclosure** (e.g. `Bambu PC FR`, UL 94 V-0) so the `ESP32-S3-WROOM-1` onboard PCB Wi-Fi antenna stays unobstructed, the `Lumberg 1503 09` metal bushings (`J8`–`J10`, bench-confirmed continuous with sleeve) remain isolated from mains `PE` and from each other (no audio ground loops), and no chassis earthing is required.
> - **Local Wall Thicknesses & Headroom:** Size the right side wall at `J8`–`J10` to **`1.0–1.5 mm`** (with `≥ Ø8.5–9.0 mm` clearance around the `Ø8.00 × 2.00 mm` knurled nut so `≥ 1.5–2.0 mm` of the `3.5 mm` collar engages the nut cleanly); size the front wall at `J1`/`SW2` (`y = 105 mm`) to **`3.0 mm`**; allow **`30–35 mm` internal vertical headroom** above the top PCB surface for vertical `4.8 mm` Faston receptacles + `1.5 mm²` wire bend radius (`PS1` height `15 mm`, `RV1` height `21 mm`, `K1` height `15.7 mm`).
> - **Mains Wire Retention:** Use **positive-locking fully insulated `TE Ultra-Pod` receptacles** on `J4`–`J7` and include a printed internal insulating divider / wire-retention rib separating the `230 V AC` harness from the SELV half of the PCB so a detached mains lead cannot bridge across the isolation barrier.

| Item | Qty | Description | Recommended Part / Order Code | Notes |
| :--- | :-: | :--- | :--- | :--- |
| **Combined AC Mains Inlet + Outlet + Fuse** | 1 | Snap-in Combined IEC `C14` Appliance Inlet + `C13` Outlet with `5×20 mm` Fuse Holder, no switch (`10 A / 250 V AC` VDE/ENEC, **`4.8 × 0.8 mm` Faston tabs**, panel cut-out `32.5 × 55.2 mm`) | **TRU COMPONENTS `TC-10088388`** (Conrad **`#2522097`**, Rich Bay `R-3014G21(B07)`) | **Bench-confirmed:** internal `PE` bridge between `C14` inlet and `C13` outlet, separate outlet `L`/`N` tabs. Fused `C14` inlet feeds `J4`/`J5` (`AC_L_IN`/`AC_N_IN`); switched `C13` outlet connects to `J6`/`J7` (`AC_L_OUT`/`AC_N_OUT`) |
| **Primary Mains Inlet Fuse** | 1 | `5×20 mm` Time-Lag HBC Ceramic Fuse for `TC-10088388` Fuse Holder | **`T6.3AH250V`** (`6.3 A` `250 V AC` HBC Ceramic, `1500 A` breaking capacity, e.g. Littelfuse `021506.3MXP`) | Protects switched amplifier mains output (`K1` rated `8 A`); PCB `F1` (`T1AH250V`) protects `IRM-03-5` + `TMOV14RP275E` |
| **Insulated Faston Crimp Receptacles** | 8 | Positive-Locking Fully Insulated Female **`4.8 × 0.8 mm`** (`0.187"`) Crimp Receptacles + `1.5 mm²` (`16 AWG`) `300/500 V` Wire | **TE Ultra-Pod** `4.8 × 0.8 mm` Positive-Locking Insulated Female Disconnects (Brown `L`, Blue `N`) | `4×` on PCB `J4`–`J7` + `4×` on `TC-10088388` (`C14` & `C13` `L`/`N`); no external `PE` wire needed (`PE` is internally bridged on `TC-10088388` and the enclosure is non-conductive) |

---

## 3. Flashing via `ESP-Prog-2` (`J2`) & Zero-Jumper USB-A Host Operation (`J1`)

Rev 2.3 preserves the Rev 2.2 **zero-jumper** workflow (`J2` `ESP-Prog-2` `2×3` `1.27 mm` shrouded header + `J1` horizontal USB-A Host port), while unifying mains and bench-flashing power through `U8` (`LM66200DRLR` on `5 V`) → `U4` (`TLV62569DBVR` `5 V → 3.33 V` buck).

1. **Step 1 — Safe Bench Flashing via `ESP-Prog-2` (`230 V AC` Completely Unplugged):**
   - On the `ESP-Prog-2` programmer, set **`JP1` = `5V`** (`VCC_U ≈ 4.6–4.7 V`) and **`JP3` = `ON`** (`IO0` auto-boot control enabled).
   - Plug the bundled `2×3` `1.27 mm` keyed ribbon cable directly into **`J2` (`PROG 1.27mm` / `5V PROG`)**. The shrouded keying notch (South, on the odd-pin wall beside pin 3) prevents reversed insertion.
   - **Pin Mapping (wired straight by Espressif name — `TXD`/`RXD` are already crossed inside `ESP-Prog-2`):**

| `J2` Pin | `ESP-Prog-2` Signal | Target Net (`UsbAmpControl`) | Destination |
| :-: | :--- | :--- | :--- |
| **1** | `ESP_EN` | `/ESP_EN_BTN` → `R18 (100 Ω)` → `/ESP_EN` | `U7` pad 3 (`EN`) |
| **2** | `VDD` (`5 V`) | `/VBUS_FLASH` *(never `+3V3`)* | `C9 (1 µF)` → `U8` (`LM66200`) pin 6 (`VIN2`) → `U4` (`TLV62569`) → `+3V3` |
| **3** | `ESP_TXD` *(bridge RX)* | `/UART0_TX` | `U7` pad 37 (`TXD0`) |
| **4** | `GND` | `GND` | Ground plane |
| **5** | `ESP_RXD` *(bridge TX)* | `/UART0_RX` | `U7` pad 36 (`RXD0`) |
| **6** | `ESP_IO0` | `/ESP_BOOT_N` | `U7` pad 27 (`IO0`) |

   - **Power safety:** `J2` Pin 2 feeds `C9` (`1 µF` low-inrush cap) → `U8` (`LM66200DRLR` dual ideal diode, true reverse-current blocking into `PS1`, `K1`, and `U9`) → `U4` (`TLV62569DBVR`) → `+3V3`. `K1` and `U9` stay completely unpowered during bench flashing (`AC` unplugged). Run `idf.py -p COMx flash monitor` (`ESP-Prog-2` handles `EN`/`IO0` auto-bootloader automatically).
2. **Step 2 — Normal Amplifier Host Operation:**
   - Unplug the `ESP-Prog-2` ribbon from `J2`.
   - Connect a standard **USB-A to Mini-B** cable from **`J1` (`USB-A HOST`)** to the Hypex `FA253`/`FA251` DSP USB port.
   - Close the insulated enclosure before applying `230 V AC`. When `GPIO 14` energizes `K1`, firmware staggers `GPIO 21` (`/VBUS_EN`) by `50 ms` to enable `U9` (`TPS2553DBVR`), delivering reverse-blocking, `154–209 mA` current-limited `5.0 V` `VBUS` to `J1` (with latched firmware shutoff on `GPIO 13` `/VBUS_FLT_N` and physical VBUS power-cycling for USB bus recovery without cutting `230 V AC`).

---

## 4. Ordering PCBA at JLCPCB (`hardware/usb_amp_control_pcb/jlcpcb/`)

1. Upload **`jlcpcb/gerbers.zip`** (`130.0 × 85.0 mm`, 2 layers, `1.6 mm` FR-4, `1 oz` Cu; separate `-PTH.drl` and `-NPTH.drl` Excellon drill files included).
2. Enable **PCB Assembly** → **Top Side Only (`Economic PCBA`)** (`51` SMT placements, `23` feeders: `13` Basic + `10` Extended).
3. Upload **`jlcpcb/bom.csv`** and **`jlcpcb/cpl.csv`**.
4. **Mandatory Pre-Order Check in JLCPCB's 3D Component Placement Viewer:** Visually confirm Pin-1 dots, keying notch, and polarity bars on **every** polarized/asymmetric SMT part before checkout:
   - **`Q1` (`SS8050`, `C2150`, `SOT-23`)** — explicitly verify single collector pin (`Pin 3`) aligns to **LEFT** pad (`(89.56, 42.80)`, `/RELAY_COIL_N`) and `B`/`E` (`Pins 1/2`) align to **RIGHT** pads (`(91.44, 43.75 / 41.85)`) *(board `180°`, CPL `90°`)*.
   - **`U4` (`TLV62569DBVR`, `C141836`, `SOT-23-5`)** — verify 3-pin side (`1=EN, 2=GND, 3=SW`) aligns **LEFT** (`x = 87.06`) with Pin-1 (`EN`) at **top-left** (`(87.06, 89.05)`), and 2-pin side (`4=VIN, 5=FB`) aligns **RIGHT** (`x = 89.34`) *(board `0°`, CPL `180°` — EasyEDA `-BR` verified)*.
   - **`U9` (`TPS2553DBVR`, `C55266`, `SOT-23-6`)** — verify Pin-1 (`IN`, `/+5V_PSU`) dot aligns to **bottom-right** pad (`(107.64, 75.45)`) *(board `180°`, CPL `0°`)*.
   - **`DZ1` (`BZT52C10`, `C2103`, `D_SOD-123`)** — verify cathode band (`Pin 1`, `/RELAY_CLAMP`) faces **SOUTH** (`(86.50, 31.05)`), facing `D2` (`M7`) cathode band (`(86.50, 34.20)`) **cathode-to-cathode** *(board `90°`, CPL `90°`)*.
   - **`J2` (`HX JN1.27-2x3 TP H4.9`, `C42372553`, `DC3-6P`)** — verify shroud keying notch faces **South (`+Y`)** on the odd-pin row (`1–3–5`) beside Pin 3 *(board `0°`, CPL `0°`)*.
   - **`U7` (`ESP32-S3-WROOM-1-N16R8`, `C2913202`)** — PCB antenna overhangs top board edge (`y < 20.0 mm`).
   - **`U8` (`LM66200DRLR`, `SOT-583-8`)**, **`U5` (`USBLC6-2SC6`, `SOT-23-6`)**, **`U1–U3` (`EL817S1`, Pin-1 bottom-right)**, **`D2` (`M7`, cathode band North)**, and **`D3–D5` (`1N4148WS`, cathode band South)**.
