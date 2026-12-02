# UsbAmpControl Rev 2.2 — Hybrid PCBA Bill of Materials & Assembly Guide

- **Project:** `usb_amp_control_pcb` (**Rev `2.2`**, KiCad `10.0.8`)
- **Board Dimensions:** **`130.0 mm × 85.0 mm`** (`x = 20.0..150.0 mm`, `y = 20.0..105.0 mm`), 2-layer FR-4 (`1.6 mm` thickness, `1.51 mm` dielectric, `1 oz` / `35 µm` Cu, Lead-Free HASL or ENIG)
- **Manufacturing Architecture (Hybrid Economic PCBA):**
  - **Factory Pre-Assembled (`F.Cu` Single-Sided Economic PCBA at JLCPCB):** All **`52` SMD components** (`22` unique LCSC feeders: **`12` `$0`-feeder Basic** + **`10` Extended**; `0` bottom-side SMD parts) arrive pre-soldered from JLCPCB via `jlcpcb/{gerbers.zip, bom.csv, cpl.csv}` — including `ESP32-S3-WROOM-1-N16R8`, `LM66200DRLR` dual ideal-diode power mux, `TPS61023DRLR` `5.06 V` synchronous boost (with `1 nF` feed-forward compensation `C21`), `TPS2553DBVR` `154–209 mA` current-limited & reverse-blocking USB Host switch (`FAULT#` → `GPIO 13`), `USBLC6-2SC6` ESD protection, `AP2112K-3.3TRG1` bench-flashing LDO, `J2` `2×3` `1.27 mm` shrouded `ESP-Prog-2` `PROG` header, `3× EL817S1(C)` SMD-4 optocouplers + `3.3 kΩ` `1206` derated trigger resistors + `100 nF` RF decoupling, `SS8050` relay driver, and `SW1` (`RST`) tactile button.
  - **Home-Soldered Through-Hole (`THT`):** **`14` large-pitch THT components** (`PS1` `Mean Well IRM-03-3.3`, `C1` `470 µF`, `K1` `Omron G2RL-2-DC3`, `F1` `5×20 mm` fuse holder, `RV1` `S14K275` MOV, `J4–J7` `4.8 × 0.8 mm` Faston tabs, `J8–J10` `3.5 mm` trigger jacks, `J1` horizontal USB-A host receptacle, and `SW2` recessed right-angle `BOOT/WIFI` tactile switch) are soldered at home.
- **Verified Safety Isolation & RF/Power Layout (Rev 2.2 Measured):**
  - **`230 V AC` Primary ↔ `SELV` Clearance / Creepage:** **`10.96 mm`** minimum air clearance / **`11.41 mm`** surface creepage around the `2.0 mm` CNC-milled slot — measured from `K1` normally-closed pads `12`/`22` (which are mains-live whenever `K1` is de-energized) to `/+3V3_PSU` (`11.11 mm` clearance / `11.56 mm` creepage to `B.Cu` `GND` zone); exceeds IEC 62368-1 reinforced insulation (`≥ 6.5 mm` clearance / `≥ 8.0 mm` creepage).
  - **`/AC_L_IN` ↔ Top Board Edge (`y = 20.0 mm`):** **`3.05 mm`** (`≥ 3.00 mm` copper-edge margin).
  - **`230 V AC` Primary ↔ `M3` Mounting Holes:** **`8.72 mm`** (`H1`), **`9.08 mm`** (`H2`) to hole edges (use **nylon standoffs** on `H1`/`H2` HV side).
  - **`230 V AC` Line ↔ Neutral:** **`2.92 mm`** minimum clearance (`≥ 2.60 mm`; `2.60 mm` minimum inter-net HV clearance overall).
  - **`SELV` ↔ `12 V` Trigger Primary Isolation Barrier:** **`7.84 mm`** minimum copper clearance (`8.03 mm` across `U1–U3` `SMDIP-4_W9.53mm_Clearance8mm`, `5000 Vrms` optocoupler rating); **`SW2` pads ↔ `J10` trigger pads = `12.94 mm`** (`≥ 8.0 mm`).
  - **Dual `2.0 mm` CNC-Milled `Edge.Cuts` Creepage Slots:** Directly beneath `K1` (`x = 73.0 mm`, `y = 30.4..41.1 mm`) and `PS1` (`x = 73.0 mm`, `y = 55.4..73.6 mm`).
  - **Switched `230 V AC` Mains Routing:** **`2.8 mm` parallel traces on both `F.Cu` and `B.Cu` (`5.6 mm` total `1 oz` copper width)** stitched with **`8×` `HV_MAINS` vias** (`2.0 mm` pad / `1.0 mm` drill across `AC_L_IN`, `AC_L_OUT`, `AC_N_IN`, `AC_N_OUT`, and `AC_L_FUSED`) through **DPDT** relay `K1` (disconnecting both `L` and `N` for unpolarized EU Schuko safety).
  - **RF, USB & Boost Power Layout:** `ESP32-S3-WROOM-1-N16R8` PCB antenna overhangs the top LV board edge (`y < 20.0 mm`) into free air with an explicit `F.Cu`+`B.Cu` copper/via keepout rule area; USB `D−`/`D+` traces are `0.28 mm` wide over unbroken `B.Cu` `GND` with **`0.47 mm` length skew** (`71.51 mm` vs `71.04 mm`); `TPS61023DRLR` (`U4`) high-current output hot-loop (`U4.6 → C5.1 → C5.2 → GND via → B.Cu GND → twin U4.4 GND vias → U4.4`) has **`10.60 mm`** total perimeter (`2.74 mm` top feed + `7.86 mm` return) and `C21` (`1 nF`) feed-forward compensation across `R14` for `66 µF` nominal output capacitance.

---

## 1A. Factory Pre-Assembled `F.Cu` SMT Parts (`jlcpcb/bom.csv` & `jlcpcb/cpl.csv` — `52` Placements, `22` Feeders: `12` Basic + `10` Extended)

| Ref | Qty | Value / Comment | KiCad Footprint | Manufacturer & MPN | LCSC Part # | JLCPCB Tier | Circuit Function |
| :--- | :-: | :--- | :--- | :--- | :---: | :---: | :--- |
| `U7` | 1 | `ESP32-S3-WROOM-1-N16R8` | `usb_amp_control_local:ESP32-S3-WROOM-1_Edge` | Espressif `ESP32-S3-WROOM-1-N16R8` (`16 MB` Flash, `8 MB` Octal PSRAM) | **`C2913202`** | Extended | Wi-Fi + Native USB-OTG Host MCU (`IO35–37` & `IO3/45/46` strictly `NC`; `IO13` = `/VBUS_FLT_N`) |
| `U8` | 1 | `LM66200DRLR` | `Package_TO_SOT_SMD:SOT-583-8` | Texas Instruments `LM66200DRLR` (`1.6–5.5 V`, `2.5 A`, `40 mΩ` Dual Ideal Diode) | **`C3235556`** | Extended | Zero-dropout automatic `+3V3_PSU` / `+3V3_LDO` power mux (`~14 mV` drop @ `350 mA`, true reverse block) |
| `U4` | 1 | `TPS61023DRLR` | `Package_TO_SOT_SMD:SOT-563` | Texas Instruments `TPS61023DRLR` (`3.7 A` Sync Boost) | **`C919459`** | Extended | True-disconnect `5.06 V` USB-OTG `VBUS` boost (`< 1 µA` shutdown when `GPIO14 = LOW`) |
| `U9` | 1 | `TPS2553DBVR` | `Package_TO_SOT_SMD:SOT-23-6` | Texas Instruments `TPS2553DBVR` (Adjustable Current-Limit Switch, Active-High `EN`, Reverse-Blocking) | **`C55266`** | Extended | `154–209 mA` (`179 mA` typ via `R16 = 150 kΩ`) USB Host `VBUS` switch protecting `PS1` (`0.9 A`), open-drain `FAULT#` → `GPIO 13` |
| `L1` | 1 | `1.0uH_6A` | `Inductor_SMD:L_Changjiang_FXL0420` | Cjiang `FXL0420-1R0-M` (`1.0 µH ±20%`, `Isat = 6 A`, `27 mΩ` shielded alloy) | **`C167203`** | Extended | Low-DCR shielded boost power inductor for `U4` |
| `U5` | 1 | `USBLC6-2SC6` | `Package_TO_SOT_SMD:SOT-23-6` | STMicroelectronics `USBLC6-2SC6` | **`C7519`** | **Basic** | Low-capacitance flow-through ESD protection on `USB_D+`, `USB_D-`, and `VBUS_USB` |
| `U6` | 1 | `AP2112K-3.3TRG1` | `Package_TO_SOT_SMD:SOT-23-5` | Diodes Inc. `AP2112K-3.3TRG1` (`600 mA`, `250 mV` dropout CMOS LDO) | **`C51118`** | Extended | MLCC-stable bench-flashing `5 V → 3.3 V` LDO fed from `J2` Pin 2 (`/VBUS_FLASH`); `0.00 µA` when `ESP-Prog-2` is unplugged |
| `J2` | 1 | `ESP-Prog-2_DC3-6P` | `usb_amp_control_local:IDC-Header_2x03_P1.27mm_Vertical_SMD_DC3-6P` | hanxia `HX JN1.27-2x3 TP H4.9` (`2×3` `1.27 mm` Shrouded Keyed SMD Box Header) | **`C42372553`** | Extended | Direct `ESP-Prog-2` `PROG` ribbon header (`1=EN, 2=VDD/5V, 3=TXD, 4=GND, 5=RXD, 6=IO0`; keying notch on odd-pin wall beside pin 3) |
| `U1`, `U2`, `U3` | 3 | `EL817S1(C)(TU)-F` | `Package_DIP:SMDIP-4_W9.53mm_Clearance8mm` | Everlight `EL817S1(C)(TU)-F` (`SMD-4` gull-wing, `5000 Vrms`, CTR **`200–400%`**) | **`C2912100`** *(alt `C106900`)* | Extended | Galvanically isolated `12 V` trigger optocouplers (`-> GPIO 1, 2, 42`) |
| `SW1` | 1 | `TS-1187A` (`RST`) | `Button_Switch_SMD:SW_Push_1P1T_XKB_TS-1187A` | XKB `TS-1187A-B-A-B` (`5.1 × 5.1 × 1.5 mm` SMD tactile) | **`C318884`** | Extended | Internal `EN` hardware reset pushbutton |
| `Q1` | 1 | `SS8050` | `Package_TO_SOT_SMD:SOT-23` | CJ `SS8050` (`40 V / 1.5 A` NPN, `1=B, 2=E, 3=C`) | **`C2150`** | **Basic** | Low-side `133 mA` relay coil driver (`GPIO 14`) |
| `D2` | 1 | `M7` | `Diode_SMD:D_SMA` | MDD `M7` (`1000 V / 1 A` rectifier, `SMA`) | **`C95872`** | **Basic** | Flyback clamp diode across `K1` relay coil (`A1`/`A2`) |
| `D3`, `D4`, `D5` | 3 | `1N4148WS` | `Diode_SMD:D_SOD-323` | CJ `1N4148WS` (`75 V / 150 mA`, `SOD-323`) | **`C2128`** | **Basic** | Reverse-polarity protection across `U1–U3` optocoupler input LEDs |
| `C3, C7, C9–C11, C13–C17` | 10 | `22uF` (`25 V X5R 1206`) | `Capacitor_SMD:C_1206_3216Metric` | Samsung `CL31A226KAHNNNE` (`22 µF`, `25 V`, `X5R`, `1206`) | **`C12891`** | **Basic** | Unified low-derating bulk MLCC bank across `+3V3_PSU`, `+3V3`, `+5V_BOOST`, `VBUS_USB`, and `U6` |
| `C2, C4, C5, C8, C12, C18–C20` | 8 | `100nF` (`100 V X7R 0805`) | `Capacitor_SMD:C_0805_2012Metric` | Samsung **`CL21B104KCFNNNE`** (`100 nF`, **`100 V`**, `X7R`, `0805`) | **`C28233`** | **Basic** | Local HF decoupling (`PS1`, `U7`, `U4` `VIN`/`VOUT`, `J1`) + `1 ms` RC RF filter (`C18–C20`) on `TRIG_P1_N..P3_N` |
| `C6, C22` | 2 | `1uF` (`50 V X7R 0805`) | `Capacitor_SMD:C_0805_2012Metric` | Samsung `CL21B105KBFNNNE` (`1 µF`, `50 V`, `X7R`, `0805`) | **`C28323`** | **Basic** | `C6`: `ESP32-S3` `EN` POR delay (`R10 = 10 kΩ`); `C22`: `U8` (`LM66200`) `+3V3` output decoupling |
| `C21` | 1 | `1nF` (`50 V X7R 0805`) | `Capacitor_SMD:C_0805_2012Metric` | Samsung `CL21B102KBCNNNC` (`1 nF`, `50 V`, `X7R`, `0805`) | **`C46653`** | **Basic** | `U4` (`TPS61023`) feed-forward compensation capacitor across `R14` (for `66 µF` nominal output capacitance) |
| `R2, R5, R7, R9–R11, R17` | 7 | `10k` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F1002T5E` (`10 kΩ ±1%`, `1/8 W`) | **`C17414`** | **Basic** | `R2` `RELAY_EN` pull-down; `R5/7/9` trigger pull-ups; `R10` `EN`, `R11` `IO0`, and `R17` `U9.FAULT#` pull-ups |
| `R4, R6, R8` | 3 | `3.3k_1/4W` (`1% 1206`) | `Resistor_SMD:R_1206_3216Metric` | FH `RS-06K3301FT` (`3.3 kΩ ±1%`, **`1/4 W` `1206`**) | **`C140029`** | Extended | Derated `12 V` trigger LED current limiters (`~157 mW` @ `+24 V`, `~165 mW` @ `−24 V`, `> 1 mA` LED @ `5 V`) |
| `R14, R16` | 2 | `150k` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F1503T5E` (`150 kΩ ±1%`, `1/8 W`) | **`C17470`** | **Basic** | `R14`: `U4` upper FB divider (`VOUT = 5.058 V`); `R16`: `U9` (`TPS2553`) `ILIM` set (`154–209 mA`) |
| `R15` | 1 | `20k` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F2002T5E` (`20 kΩ ±1%`, `1/8 W`) | **`C4328`** | **Basic** | `TPS61023DRLR` lower feedback divider (`FB → GND`) |
| `R1` | 1 | `470R` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F4700T5E` (`470 Ω ±1%`, `1/8 W`) | **`C17710`** | **Basic** | `GPIO 14` → `Q1` (`SS8050`) base drive (`~5.3 mA` into deep saturation) |
| `FID1`, `FID2` | 2 | *(Optical Fiducials)* | `Fiducial:Fiducial_1mm_Mask2mm` | Bare copper optical alignment marks on `F.Cu` | — | — | Excluded from BOM & CPL (`in_bom = no`, `exclude_from_pos_files = yes`) |

---

## 1B. Home-Soldered Through-Hole (`THT`) Parts (`exclude_from_pos_files = True` — Skipped by JLCPCB PCBA)

| Ref | Qty | Value / Function | KiCad Footprint | Recommended Part / MPN | Key Rating / Notes |
| :--- | :-: | :--- | :--- | :--- | :--- |
| `PS1` | 1 | `IRM-03-3.3` Isolated AC/DC PSU | `usb_amp_control_local:Converter_ACDC_MeanWell_IRM-03-xx_THT_D1.0mm` | **Mean Well `IRM-03-3.3`** | `85–305 V AC` in → `3.3 V DC ±2.5% / 900 mA` (`3 W`) SELV, built-in EN55032 Class B EMI filter, `< 0.075 W` no-load (`1.00 mm` AC / `0.95 mm` DC drills) |
| `C1` | 1 | `470 µF / 10 V` Radial Electrolytic Cap | `Capacitor_THT:CP_Radial_D8.0mm_P3.50mm` | Panasonic `EEU-FR1A471` (`8 mm` dia, `3.5 mm` pitch, `105 °C` low-ESR) | Bulk reservoir right next to `PS1` buffering `133 mA` relay step & Wi-Fi peaks |
| `K1` | 1 | `Omron G2RL-2-DC3` Power Relay (`DPDT`) | `Relay_THT:Relay_DPDT_Omron_G2RL-2` | Omron **`G2RL-2 DC3`** (`AgNi` contacts) | **`3 V DC` coil** (`133 mA`, `22.5 Ω`), `8 A / 250 V AC` 2-pole DPDT; **`AgNi` contacts — limit switched outlet to a single Hypex amplifier**; firmware enforces `20 s` SMPS off-cooldown |
| `J4`, `J5`, `J6`, `J7` | 4 | **`4.8 × 0.8 mm`** Vertical PCB Faston Tab (`L_IN`, `N_IN`, `L_OUT`, `N_OUT`) | `usb_amp_control_local:Faston_Tab_4.8x0.8mm_Vertical_Keystone_1212` | **TE `1-726388-2`** (Conrad **`#808197`**) / **Keystone `1212`** / **Vogt `382508.68`** | **`0.187" × 0.032"` (`4.75/4.8 × 0.81 mm`)** dual-leg (`5.08 mm` pitch, `1.40 mm` drill) vertical male spade tab |
| `F1` | 1 | `5×20 mm` PCB Fuse Holder + Fuse | `Fuse:Fuseholder_Cylinder-5x20mm_Schurter_0031_8201_Horizontal_Open` | Schurter `0031.8201` (+ cover `0853.0551`) + **`T1AH250V`** HBC ceramic fuse | Dedicated `1 A` time-lag high-breaking-capacity (`1500 A`) `250 V AC` ceramic fuse protecting the `3 W` `IRM-03-3.3` branch |
| `RV1` | 1 | `275 V AC` Metal Oxide Varistor (`MOV`) | `usb_amp_control_local:RV_Disc_D15.5mm_W4.9mm_P7.5mm_D1.2mm` | **EPCOS / TDK `S14K275`** (Conrad **`#500675`**) / Bourns `MOV-14D471K` | `275 V AC` continuous surge clamp directly downstream of `F1` (`1.20 mm` drills, `5.74 mm` body clearance to `PS1`) |
| `J8`, `J9`, `J10` | 3 | `3.5 mm` Threaded Panel/PCB Trigger Jack + Nut | `usb_amp_control_local:Jack_3.5mm_Lumberg_1503_09_Horizontal` | **Lumberg `1503 09`** (Conrad **`#738813`**, flush at right PCB edge with `3.5 mm` overhanging threaded collar & nut) | `5` slotted PTH lugs; `Tip` (`Pin 3`) = `+12 V` Trigger (`5–24 V` safe), `Sleeve` (`Pin 1`) = Isolated Return. **Bench-confirmed: metal bushing is electrically continuous with Sleeve** — non-conductive enclosure mandatory |
| `J1` | 1 | Horizontal USB-A Host Receptacle | `usb_amp_control_local:USB_A_JingExtension_902-131A1011D10100_Horizontal` | **Jing Extension `902-131A1011D10100`** (LCSC **`C2345`**) | Dedicated USB-OTG Host port (`VBUS` via `U9` `154–209 mA`, `D−`/`D+` via `U5` ESD); front mouth sits `+1.00 mm` proud of bottom PCB edge (`y = 105.0 mm`), `2.00 mm` inside `3.0 mm` enclosure outer wall (`0.95 mm` signal / `2.20 mm` shell drills) |
| `SW2` | 1 | Right-Angle Recessed `BOOT/WIFI` Pushbutton | `usb_amp_control_local:SW_Push_RightAngle_GSwitch_GT-TC101A-H055-L1` | **G-Switch `GT-TC101A-H055-L1`** (LCSC **`C19725386`**) | `GPIO 0` Eco-Sleep wake (short press) & `5 s` Wi-Fi credential reset; `CH = 4.0 mm`, `H = 5.5 mm`, plunger tip at `y = 106.20 mm` (`+1.20 mm` proud of PCB edge → **`1.80 mm` recessed** behind outer face of `3.0 mm` front wall for accidental-press-proof pin access) |
| `H1`–`H4` | 4 | `M3` Non-Plated Mounting Holes | `MountingHole:MountingHole_3.2mm_M3` | `M3` standoffs (`122.0 × 77.0 mm` hole pattern; **nylon on `H1`/`H2` HV side**) | `(24.0, 24.0)`, `(24.0, 101.0)`, `(146.0, 24.0)`, `(146.0, 101.0) mm` (`3.20 mm` NPTH) |

---

## 2. Non-Conductive Enclosure, Mains Inlet/Outlet & Wiring (`4.8 × 0.8 mm` Faston System)

> **Enclosure Note:** Use a **non-conductive enclosure** (e.g. `Bambu PC FR`, UL 94 V-0; `~2 mm` local wall thickness at `J8`–`J10`, `3 mm` wall at front edge `J1`/`SW2`) so the `ESP32-S3-WROOM-1` onboard PCB Wi-Fi antenna stays unobstructed, the `Lumberg 1503 09` metal bushings (`J8`–`J10`, bench-confirmed continuous with sleeve) remain isolated from mains `PE` and from each other (no audio ground loops), and no chassis earthing is required.

| Item | Qty | Description | Recommended Part / Order Code | Notes |
| :--- | :-: | :--- | :--- | :--- |
| **Combined AC Mains Inlet + Outlet + Fuse** | 1 | Snap-in Combined IEC `C14` Appliance Inlet + `C13` Outlet with `5×20 mm` Fuse Holder, no switch (`10 A / 250 V AC` VDE/ENEC, **`4.8 × 0.8 mm` Faston tabs**, panel cut-out `32.5 × 55.2 mm`) | **TRU COMPONENTS `TC-10088388`** (Conrad **`#2522097`**, Rich Bay `R-3014G21(B07)`) | **Bench-confirmed:** internal `PE` bridge between `C14` inlet and `C13` outlet, separate outlet `L`/`N` tabs. Fused `C14` inlet feeds `J4`/`J5` (`AC_L_IN`/`AC_N_IN`); switched `C13` outlet connects to `J6`/`J7` (`AC_L_OUT`/`AC_N_OUT`) |
| **Primary Mains Inlet Fuse** | 1 | `5×20 mm` Time-Lag HBC Ceramic Fuse for `TC-10088388` Fuse Holder | **`T6.3AH250V`** (`6.3 A` `250 V AC` HBC Ceramic, `1500 A` breaking capacity, e.g. Littelfuse `021506.3MXP`) | Protects switched single-amplifier mains output (`K1` rated `8 A`); PCB `F1` (`T1AH250V`) protects `IRM-03-3.3` |
| **Insulated Faston Crimp Receptacles** | 8 | Fully Insulated Female **`4.8 × 0.8 mm`** (`0.187"`) Crimp Receptacles + `1.5 mm²` (`16 AWG`) `300/500 V` Wire | TE Ultra-Pod / PIDG `4.8 × 0.8 mm` Insulated Female Disconnects (Brown `L`, Blue `N`) | `4×` on PCB `J4`–`J7` + `4×` on `TC-10088388` (`C14` & `C13` `L`/`N`); no external `PE` wire needed (`PE` is internally bridged on `TC-10088388` and the enclosure is non-conductive) |

---

## 3. Flashing via `ESP-Prog-2` (`J2`) & Zero-Jumper USB-A Host Operation (`J1`)

Rev 2.2 replaces the Rev 2.1 USB-C/jumper combo (`JP1`) with a dedicated **`ESP-Prog-2` `2×3` `1.27 mm` shrouded header (`J2`)** for flashing/serial logs and a dedicated **horizontal USB-A Host port (`J1`)** for the Hypex amplifier — **zero jumpers to move between bench flashing and production operation**.

1. **Step 1 — Safe Bench Flashing via `ESP-Prog-2` (`230 V AC` Completely Unplugged):**
   - On the `ESP-Prog-2` programmer, set **`JP1` = `5V`** (`VCC_U ≈ 4.6–4.7 V`) and **`JP3` = `ON`** (power output enabled).
   - Plug the bundled `2×3` `1.27 mm` keyed ribbon cable directly into **`J2` (`PROG 1.27mm` / `5V UNPLUG AC`)**. The shrouded keying notch (on the odd-pin wall beside pin 3) prevents reversed insertion.
   - **Pin Mapping (wired straight by Espressif name — `TXD`/`RXD` are already crossed inside `ESP-Prog-2`):**

| `J2` Pin | `ESP-Prog-2` Signal | Target Net (`UsbAmpControl`) | Destination |
| :-: | :--- | :--- | :--- |
| **1** | `ESP_EN` | `/ESP_EN` | `U7` pad 3 (`EN`) |
| **2** | `VDD` (`5 V`) | `/VBUS_FLASH` *(never `+3V3`)* | `U6` (`AP2112K-3.3`) pins 1 & 3 |
| **3** | `ESP_TXD` *(bridge RX)* | `/UART0_TX` | `U7` pad 37 (`TXD0`) |
| **4** | `GND` | `GND` | Ground plane |
| **5** | `ESP_RXD` *(bridge TX)* | `/UART0_RX` | `U7` pad 36 (`RXD0`) |
| **6** | `ESP_IO0` | `/ESP_BOOT_N` | `U7` pad 27 (`IO0`) |

   - **Power safety:** `J2` Pin 2 feeds `U6` (`AP2112K-3.3TRG1`, ≤ `6.0 V` operating) → `U8` (`LM66200DRLR` dual ideal diode, true reverse-current blocking into `PS1`) → `+3V3`. `U9` (`TPS2553DBVR`) blocks any back-feed on `J1`. Run `idf.py -p COMx flash monitor` (`ESP-Prog-2` handles `EN`/`IO0` auto-bootloader automatically).
2. **Step 2 — Normal Amplifier Host Operation:**
   - Unplug the `ESP-Prog-2` ribbon from `J2` (`U6` is completely unpowered → **`0.00 µA`** standby loss).
   - Connect a standard **USB-A to Mini-B** cable from **`J1` (`USB-A HOST`)** to the Hypex `FA253`/`FA251` DSP USB port.
   - Close the insulated enclosure before applying `230 V AC`. When `GPIO 14` energizes `K1`, `U4` (`TPS61023DRLR`) + `U9` (`TPS2553DBVR`) deliver reverse-blocking, `154–209 mA` current-limited `5.06 V` `VBUS` to `J1` (protecting the `900 mA` `IRM-03-3.3` rail from external USB faults and signaling overcurrent via `/VBUS_FLT_N` on `GPIO 13`).

---

## 4. Ordering PCBA at JLCPCB (`hardware/usb_amp_control_pcb/jlcpcb/`)

1. Upload **`jlcpcb/gerbers.zip`** (`130.0 × 85.0 mm`, 2 layers, `1.6 mm` FR-4, `1 oz` Cu; separate `-PTH.drl` and `-NPTH.drl` Excellon drill files included).
2. Enable **PCB Assembly** → **Top Side Only (`Economic PCBA`)** (`52` SMT placements, `22` feeders: `12` Basic + `10` Extended).
3. Upload **`jlcpcb/bom.csv`** and **`jlcpcb/cpl.csv`**.
4. **Mandatory Pre-Order Check in JLCPCB's 3D Component Placement Viewer:** Visually confirm Pin-1 dots, keying notch, and polarity bars on **every** polarized/asymmetric SMT part before checkout:
   - **`Q1` (`SS8050`, `C2150`, `SOT-23`)** — explicitly verify single collector pin (`Pin 3`) aligns to top pad (`y = 37.5 mm`, `/RELAY_COIL_N`) and `B`/`E` (`Pins 1/2`) align to bottom pads (`y = 39.4 mm`) *(board `180°`, CPL `90°` — flagged per Rev 2.2 D8)*.
   - **`U9` (`TPS2553DBVR`, `C55266`, `SOT-23-6`)** — verify Pin-1 (`IN`) dot aligns to right/bottom pad (`+5V_BOOST`) *(board `180°`, CPL `0°`)*.
   - **`J2` (`HX JN1.27-2x3 TP H4.9`, `C42372553`, `DC3-6P`)** — verify shroud keying notch faces **South (`+Y`)** on the odd-pin row (`1–3–5`) beside Pin 3 *(board `0°`, CPL `0°`)*.
   - **`U7` (`ESP32-S3-WROOM-1-N16R8`, `C2913202`)** — PCB antenna overhangs top board edge (`y < 20.0 mm`).
   - **`U8` (`LM66200DRLR`, `SOT-583-8`)**, **`U4` (`TPS61023DRLR`, `SOT-563`)**, **`U5` (`USBLC6-2SC6`, `SOT-23-6`)**, **`U6` (`AP2112K-3.3TRG1`, `SOT-23-5`)**, **`U1–U3` (`EL817S1`, Pin-1 bottom-right)**, **`D2` (`M7`, cathode bar)**, and **`D3–D5` (`1N4148WS`, cathode bar)**.
