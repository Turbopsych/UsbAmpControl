# UsbAmpControl Rev 2.1 — Hybrid PCBA Bill of Materials & Assembly Guide

- **Project:** `usb_amp_control_pcb` (**Rev `2.1`**, KiCad `10.0.8`)
- **Board Dimensions:** **`130.0 mm × 85.0 mm`**, 2-layer FR-4 (`1.6 mm` thickness, `1 oz` / `35 µm` Cu, Lead-Free HASL or ENIG)
- **Manufacturing Architecture (Hybrid Economic PCBA):**
  - **Factory Pre-Assembled (`F.Cu` Single-Sided Economic PCBA at JLCPCB):** All **`53` SMD components** (`ESP32-S3-WROOM-1-N16R8`, `LM66200DRLR` dual ideal-diode power mux, `TPS61023DRLR` `5.06 V` synchronous boost, `AP2151WG-7` `500 mA` reverse-blocking USB Host switch, `TYPE-C-31-M-12` USB-C + `USBLC6-2SC6` ESD, `AP2112K-3.3TRG1` MLCC-stable bench-flashing LDO, `3× EL817S1` SMD-4 optocouplers + `100 nF` RF decoupling, `SS8050` relay driver, `TS-1187A` `RST`/`BOOT` buttons, and **`15` unique `$0`-feeder JLCPCB Basic** passive/diode reels; `0` bottom-side SMD parts) arrive pre-soldered from JLCPCB via `jlcpcb/{gerbers.zip, bom.csv, cpl.csv}`.
  - **Home-Soldered Chunky Through-Hole (`THT`):** Only **`14` large-pitch THT components** (`PS1` `Mean Well IRM-03-3.3`, `C1` `470 µF`, `K1` `Omron G2RL-2-DC3`, `F1` `5×20 mm` fuse holder, `RT1` NTC, `RV1` MOV, `J4–J7` `4.8 × 0.8 mm` Faston tabs, `J8–J10` `3.5 mm` trigger jacks, and `JP1` `1×3` USB mode jumper) are soldered at home in ~10 minutes.
- **Verified Safety Isolation & RF/Power Layout:**
  - **`230 V AC` Primary ↔ `SELV` Copper Clearance:** **`18.00 mm`** (`>= 14.0 mm` reinforced target; exceeds IEC 62368-1 `>= 6.5 mm` reinforced insulation requirement by `> 2.7×`)
  - **`230 V AC` Primary ↔ `M3` Mounting Hole Clearance:** **`8.70 mm`** (`>= 8.0 mm` target; use nylon standoffs on `H1`/`H2` HV side)
  - **`SELV` ↔ `12 V` Trigger Primary Isolation Barrier:** **`7.83 mm`** minimum pad-to-pad (`8.03 mm` across `U1–U3` `SMDIP-4_W9.53mm_Clearance8mm`, `5000 Vrms` optocoupler rating)
  - **Dual `2.0 mm` CNC-Milled `Edge.Cuts` Creepage Slots:** Directly beneath `K1` (`x = 73.0 mm`) and `PS1` (`x = 73.0 mm`)
  - **Switched `230 V AC` Mains Routing:** **`2.8 mm` parallel stitched traces on both `F.Cu` and `B.Cu` (`5.6 mm` total `1 oz` copper width)** through **DPDT** relay `K1` (disconnecting both `L` and `N` for unpolarized EU Schuko safety)
  - **RF & High-Current Layout:** `ESP32-S3-WROOM-1-N16R8` PCB antenna overhangs the top LV board edge (`y < 20.0 mm`) into free air with an explicit `F.Cu`+`B.Cu` copper/via keepout rule area; `TPS61023DRLR` (`U4`) switching loop (`VOUT` ↔ `C5` `100 nF` ↔ `GND`) is **`~2.15 mm`** over a continuous, unbroken `B.Cu` `GND` plane.

---

## 1A. Factory Pre-Assembled `F.Cu` SMT Parts (`jlcpcb/bom.csv` & `jlcpcb/cpl.csv` — `53` Placements, `24` Feeders: `15` Basic + `9` Extended)

| Ref | Qty | Value / Comment | KiCad Footprint | Manufacturer & MPN | LCSC Part # | JLCPCB Tier | Circuit Function |
| :--- | :-: | :--- | :--- | :--- | :---: | :---: | :--- |
| `U7` | 1 | `ESP32-S3-WROOM-1-N16R8` | `usb_amp_control_local:ESP32-S3-WROOM-1_Edge` | Espressif `ESP32-S3-WROOM-1-N16R8` (`16 MB` Flash, `8 MB` Octal PSRAM) | **`C2913202`** | Extended | Wi-Fi + Native USB-OTG Host MCU (`IO35–37` & `IO3/45/46` strictly `NC`) |
| `U8` | 1 | `LM66200DRLR` | `Package_TO_SOT_SMD:SOT-583-8` | Texas Instruments `LM66200DRLR` (`1.6–5.5 V`, `2.5 A`, `40 mΩ` Dual Ideal Diode) | **`C3235556`** | Extended | Zero-dropout automatic `+3V3_PSU` / `+3V3_LDO` power mux (`~14 mV` drop @ `350 mA`, true reverse block) |
| `U4` | 1 | `TPS61023DRLR` | `Package_TO_SOT_SMD:SOT-563` | Texas Instruments `TPS61023DRLR` (`3.7 A` Sync Boost) | **`C919459`** | Extended | True-disconnect `5.06 V` USB-OTG `VBUS` boost (`< 1 µA` shutdown when `GPIO14 = LOW`) |
| `U9` | 1 | `AP2151WG-7` | `Package_TO_SOT_SMD:SOT-23-5` | Diodes Inc. `AP2151WG-7` (`500 mA` High-Side Switch, Active-High `EN`) | **`C110464`** | Extended | `500 mA` current-limited & reverse-blocking USB Host `VBUS` switch (`EN = GPIO14`) |
| `L1` | 1 | `1.0uH_6A` | `Inductor_SMD:L_Changjiang_FXL0420` | Cjiang `FXL0420-1R0-M` (`1.0 µH ±20%`, `Isat = 6 A`, `27 mΩ` shielded alloy) | **`C167203`** | Extended | Low-DCR shielded boost power inductor for `U4` |
| `J1` | 1 | `TYPE-C-31-M-12` | `usb_amp_control_local:USB_C_Receptacle_HRO_TYPE-C-31-M-12_Edge` | HRO `TYPE-C-31-M-12` (`16-Pin` SMD + THT shield tabs) | **`C165948`** | Extended | Onboard USB-C port (Hypex DSP USB-OTG Host via C-to-Mini-B cable & initial PC USB-JTAG flashing) |
| `U5` | 1 | `USBLC6-2SC6` | `Package_TO_SOT_SMD:SOT-23-6` | STMicroelectronics `USBLC6-2SC6` | **`C7519`** | **Basic** | Low-capacitance flow-through ESD protection on `USB_D+`, `USB_D-`, and `VBUS_USB` |
| `U6` | 1 | `AP2112K-3.3TRG1` | `Package_TO_SOT_SMD:SOT-23-5` | Diodes Inc. `AP2112K-3.3TRG1` (`600 mA`, `250 mV` dropout CMOS LDO) | **`C51118`** | Extended | MLCC-stable bench-flashing `5 V → 3.3 V` LDO (active ONLY when `JP1 = 1-2 PC_FLASH`; `0.00 µA` in `AMP_HOST`) |
| `U1`, `U2`, `U3` | 3 | `EL817S1(C)(TU)-F` | `Package_DIP:SMDIP-4_W9.53mm_Clearance8mm` | Everlight `EL817S1(C)(TU)-F` (`SMD-4` gull-wing, `5000 Vrms`, CTR `130–260%`) | **`C2912100`** *(alt `C106900`)* | Extended | Galvanically isolated `12 V` trigger optocouplers (`-> GPIO 1, 2, 42`) |
| `SW1`, `SW2` | 2 | `TS-1187A` (`RST` / `BOOT`) | `Button_Switch_SMD:SW_Push_1P1T_XKB_TS-1187A` | XKB `TS-1187A-B-A-B` (`5.1 × 5.1 × 1.5 mm` SMD tactile) | **`C318884`** | Extended | `SW1` = `EN` Reset; `SW2` = `GPIO 0` ROM Bootloader & `5 s` Wi-Fi credential reset |
| `Q1` | 1 | `SS8050` | `Package_TO_SOT_SMD:SOT-23` | CJ `SS8050` (`40 V / 1.5 A` NPN, `1=B, 2=E, 3=C`) | **`C2150`** | **Basic** | Low-side `133 mA` relay coil & status LED driver |
| `D2` | 1 | `M7` | `Diode_SMD:D_SMA` | MDD `M7` (`1000 V / 1 A` rectifier, `SMA`) | **`C95872`** | **Basic** | Flyback clamp diode across `K1` relay coil (`A1`/`A2`) |
| `D3`, `D4`, `D5` | 3 | `1N4148WS` | `Diode_SMD:D_SOD-323` | CJ `1N4148WS` (`75 V / 150 mA`, `SOD-323`) | **`C2128`** | **Basic** | Reverse-polarity protection across `U1–U3` optocoupler input LEDs |
| `LED1` | 1 | `KT-0805G` | `LED_SMD:LED_0805_2012Metric` | Hubei KENTO `KT-0805G` (Emerald Green `0805`) | **`C2297`** | **Basic** | Relay-energized (`GPIO 14 = ON`) visual status indicator |
| `C3, C7, C9–C11, C13–C17` | 10 | `22uF` (`25 V X5R 1206`) | `Capacitor_SMD:C_1206_3216Metric` | Samsung `CL31A226KAHNNNE` (`22 µF`, `25 V`, `X5R`, `1206`) | **`C12891`** | **Basic** | Unified low-derating bulk MLCC bank across `+3V3_PSU`, `+3V3`, `+5V_BOOST`, `VBUS_USB`, and `U6` |
| `C2, C4, C5, C8, C12, C18–C20` | 8 | `100nF` (`50 V X7R 0805`) | `Capacitor_SMD:C_0805_2012Metric` | Samsung `CL21B104KBCNNNC` (`100 nF`, `50 V`, `X7R`, `0805`) | **`C28233`** | **Basic** | Local HF decoupling (`PS1`, `U7`, `U4` `VIN`/`VOUT`, `J1`) + `1 ms` RC RF filter (`C18–C20`) on `TRIG_P1_N..P3_N` |
| `C6` | 1 | `1uF` (`50 V X7R 0805`) | `Capacitor_SMD:C_0805_2012Metric` | Samsung `CL21B105KBFNNNE` (`1 µF`, `50 V`, `X7R`, `0805`) | **`C28323`** | **Basic** | `ESP32-S3` `EN` power-on reset RC delay capacitor (with `R10 = 10 kΩ`) |
| `R2, R5, R7, R9–R11` | 6 | `10k` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F1002T5E` (`10 kΩ ±1%`, `1/8 W`) | **`C17414`** | **Basic** | `R2` `RELAY_EN` pull-down; `R5/7/9` trigger pull-ups; `R10` `EN` & `R11` `IO0` pull-ups |
| `R4, R6, R8` | 3 | `2.2k_1/4W` (`1% 1206`) | `Resistor_SMD:R_1206_3216Metric` | UNI-ROYAL `1206W4F2201T5E` (`2.2 kΩ ±1%`, **`1/4 W` `1206`**) | **`C17948`** | **Basic** | `12 V` trigger LED current limiters (`53 mW` @ `12 V`; safely withstands accidental `24 V` `236 mW`) |
| `R12, R13` | 2 | `5.1k` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F5101T5E` (`5.1 kΩ ±1%`, `1/8 W`) | **`C27834`** | **Basic** | Separate USB-C `CC1` / `CC2` `Rd` pull-downs for reversible USB-C PC flashing |
| `R14` | 1 | `150k` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F1503T5E` (`150 kΩ ±1%`, `1/8 W`) | **`C17470`** | **Basic** | `TPS61023DRLR` upper feedback divider (`VOUT = 0.595 V × (1 + 150k/20k) = 5.058 V`) |
| `R15` | 1 | `20k` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F2002T5E` (`20 kΩ ±1%`, `1/8 W`) | **`C4328`** | **Basic** | `TPS61023DRLR` lower feedback divider (`FB → GND`) |
| `R1` | 1 | `470R` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F4700T5E` (`470 Ω ±1%`, `1/8 W`) | **`C17710`** | **Basic** | `GPIO 14` → `Q1` (`SS8050`) base drive (`~5.3 mA` into deep saturation) |
| `R3` | 1 | `1k` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F1001T5E` (`1 kΩ ±1%`, `1/8 W`) | **`C17513`** | **Basic** | Current-limiting resistor for relay status `LED1` |
| `FID1`, `FID2` | 2 | *(Optical Fiducials)* | `Fiducial:Fiducial_1mm_Mask2mm` | Bare copper optical alignment marks on `F.Cu` | — | — | Excluded from BOM & CPL (`in_bom = no`, `exclude_from_pos_files = yes`) |

---

## 1B. Home-Soldered Through-Hole (`THT`) Parts (`exclude_from_pos_files = True` — Skipped by JLCPCB PCBA)

| Ref | Qty | Value / Function | KiCad Footprint | Recommended Part / MPN | Key Rating / Notes |
| :--- | :-: | :--- | :--- | :--- | :--- |
| `PS1` | 1 | `IRM-03-3.3` Isolated AC/DC PSU | `Converter_ACDC:Converter_ACDC_MeanWell_IRM-03-xx_THT` | **Mean Well `IRM-03-3.3`** | `85–305 V AC` in → `3.3 V DC ±2.5% / 900 mA` (`3 W`) SELV, built-in EN55032 Class B EMI filter, `< 0.075 W` no-load |
| `C1` | 1 | `470 µF / 10 V` Radial Electrolytic Cap | `Capacitor_THT:CP_Radial_D8.0mm_P3.50mm` | Panasonic `EEU-FR1A471` (`8 mm` dia, `3.5 mm` pitch, `105 °C` low-ESR) | Bulk reservoir right next to `PS1` buffering `133 mA` relay step & Wi-Fi peaks |
| `K1` | 1 | `Omron G2RL-2-DC3` Power Relay (`DPDT`) | `Relay_THT:Relay_DPDT_Omron_G2RL-2` | Omron **`G2RL-2 DC3`** (`AgNi` contacts; pin-compatible `AgSnO2` alt: Finder `40.52.9.003.4000`) | **`3 V DC` coil** (`133 mA`, `22.5 Ω`), **`8 A / 250 V AC` 2-pole DPDT**; firmware enforces `20 s` SMPS NTC off-cooldown |
| `J4`, `J5`, `J6`, `J7` | 4 | **`4.8 × 0.8 mm`** Vertical PCB Faston Tab (`L_IN`, `N_IN`, `L_OUT`, `N_OUT`) | `usb_amp_control_local:Faston_Tab_4.8x0.8mm_Vertical_Keystone_1212` | **TE `1-726388-2`** (Conrad **`#808197`**) / **Keystone `1212`** / **Vogt `382508.68`** | **`0.187" × 0.032"` (`4.75/4.8 × 0.81 mm`)** dual-leg (`5.08 mm` pitch, `1.40 mm` drill) vertical male spade tab |
| `F1` | 1 | `5×20 mm` PCB Fuse Holder + Fuse | `Fuse:Fuseholder_Cylinder-5x20mm_Schurter_0031_8201_Horizontal_Open` | Schurter `0031.8201` (+ cover `0853.0551`) + **`T1AL250V`** ceramic fuse | Dedicated `1 A` time-lag `250 V AC` fuse protecting the `3 W` `IRM-03-3.3` branch |
| `RT1` | 1 | `10 Ω` Inrush NTC Thermistor | `Resistor_THT:R_Axial_DIN0309_L9.0mm_D3.2mm_P12.70mm_Horizontal` | TDK/EPCOS `B57153S0100M` or `NTC 10D-9` | Limits primary capacitive plug-in inrush current |
| `RV1` | 1 | `275 V AC` Metal Oxide Varistor (`MOV`) | `Varistor:RV_Disc_D15.5mm_W4.9mm_P7.5mm` | **EPCOS / TDK `S14K275`** (Conrad **`#500675`**) / Bourns `MOV-14D471K` | `275 V AC` continuous surge clamp downstream of `F1` + `RT1` |
| `J8`, `J9`, `J10` | 3 | `3.5 mm` Threaded Panel/PCB Trigger Jack + Nut | `usb_amp_control_local:Jack_3.5mm_Lumberg_1503_09_Horizontal` | **Lumberg `1503 09`** (Conrad **`#738813`**, flush at right PCB edge with `3.5 mm` overhanging threaded collar & nut) | `5` slotted PTH lugs; `Tip` (`Pin 3`) = `+12 V` Trigger (`5–24 V` safe), `Sleeve` (`Pin 1`) = Isolated Return (TS & TRS compatible) |
| `JP1` | 1 | `1×3` `2.54 mm` Male Pin Header + Shunt Jumper (`JP_USB`) | `Connector_PinHeader_2.54mm:PinHeader_1x03_P2.54mm_Vertical` | Standard `2.54 mm` `1×3` pin header + `2.54 mm` shorting jumper cap | **`1–2` = `PC_FLASH`** (initial USB-JTAG firmware upload); **`2–3` = `AMP_HOST`** (normal Hypex USB-OTG host via C-to-Mini-B cable) |
| `J2` *(DNP)* | 0 | `1×4` `2.54 mm` Optional UART0 Debug Pads (`J_DBG`) | `Connector_PinHeader_2.54mm:PinHeader_1x04_P2.54mm_Vertical` | *Leave unpopulated* (`1=GND, 2=+3V3, 3=TXD0, 4=RXD0`) | Exposed THT pads for optional serial console debugging |
| `H1`–`H4` | 4 | `M3` Non-Plated Mounting Holes | `MountingHole:MountingHole_3.2mm_M3` | `M3` standoffs (`122.0 × 77.0 mm` hole pattern; **nylon on `H1`/`H2` HV side**) | `(24.0, 24.0)`, `(24.0, 101.0)`, `(146.0, 24.0)`, `(146.0, 101.0) mm` |

---

## 2. Non-Conductive Enclosure, Mains Inlet/Outlet & Wiring (`4.8 × 0.8 mm` Faston System)

> **Enclosure Note:** Use a **non-conductive (plastic / 3D-printed, e.g. ABS/PC UL94 V-0) enclosure** so the `ESP32-S3-WROOM-1` onboard PCB Wi-Fi antenna stays unobstructed, the `3.5 mm` trigger jacks (`J8`–`J10`) remain isolated from mains `PE` (no audio ground loops), and no chassis earthing is required.

| Item | Qty | Description | Recommended Part / Order Code | Notes |
| :--- | :-: | :--- | :--- | :--- |
| **Combined AC Mains Inlet + Outlet + Fuse** | 1 | Snap-in Combined IEC `C14` Appliance Inlet + `C13` Outlet with `5×20 mm` Fuse Holder, no switch (`10 A / 250 V AC` VDE/ENEC, **`4.8 × 0.8 mm` Faston tabs**, panel cut-out `32.5 × 55.2 mm`) | **TRU COMPONENTS `TC-10088388`** (Conrad **`#2522097`**, Rich Bay `R-3014G21(B07)`) | Fused `C14` inlet feeds `J4`/`J5` (`AC_L_IN` / `AC_N_IN`); switched `C13` outlet connects to `J6`/`J7` (`AC_L_OUT` / `AC_N_OUT`); `PE` (`E`) is internally connected between `C14` and `C13` |
| **Primary Mains Inlet Fuse** | 1 | `5×20 mm` Time-Lag Ceramic Fuse for `TC-10088388` Fuse Holder | **`T6.3AL250V`** (`6.3 A` `250 V AC` HBC Ceramic, e.g. Littelfuse `021506.3MXP`) | Protects switched amplifier mains output (`K1` rated `8 A`); PCB `F1` (`T1AL250V`) protects `IRM-03-3.3` |
| **Insulated Faston Crimp Receptacles** | 8 | Fully Insulated Female **`4.8 × 0.8 mm`** (`0.187"`) Crimp Receptacles + `1.5 mm²` (`16 AWG`) `300/500 V` Wire | TE Ultra-Pod / PIDG `4.8 × 0.8 mm` Insulated Female Disconnects (Brown `L`, Blue `N`) | `4×` on PCB `J4`–`J7` + `4×` on `TC-10088388` (`C14` & `C13` `L`/`N`); no external `PE` wire needed (`PE` is internally bridged on `TC-10088388` and the enclosure is non-conductive) |

---

## 3. Foolproof First-Time Firmware Flashing & `JP1` (`PC_FLASH` vs `AMP_HOST`) Guide

1. **Step 1 — Safe Bench Flashing from PC (`230 V AC` Completely Unplugged):**
   - Place the `2.54 mm` jumper cap on **`JP1` Pins `1–2` (`1-2:PC_FLASH`)**.
   - Connect a USB-C cable from your PC to `J1` (`USB-OTG` USB-C port).
   - **Why this is 100% foolproof:** In `1–2` (`PC_FLASH`), `J1` `VBUS` (`5 V` from PC) feeds `U6` (`AP2112K-3.3TRG1`) → `U8` (`LM66200DRLR` ideal diode, `~15 mV` drop, zero reverse leakage into `IRM-03-3.3`) → `+3V3` to power `U7` (`ESP32-S3-WROOM-1-N16R8`). **`JP1 Pin 3` (`+5V_HOST`) is physically open**, and `U9` (`AP2151WG-7`) blocks reverse current and isolates `U4` (`TPS61023`).
   - If the blank factory `ESP32-S3` does not enumerate immediately as `USB JTAG/serial debug unit`, hold **`SW2` (`BOOT/WIFI`)**, tap **`SW1` (`RST`)**, release **`SW2`**, and run `idf.py -p COMx flash`.
2. **Step 2 — Normal Amplifier Host Operation (`JP1` = `2-3:AMP_HOST`):**
   - Unplug the PC USB-C cable and **move the `JP1` jumper cap to Pins `2–3` (`2-3:AMP_HOST`)**.
   - **HOST MODE WARNING:** Connect `J1` **only** via a USB-C-to-Mini-B cable to the Hypex `FA253`/`FA251` DSP USB port (`HOST: C-TO-MINI-B ONLY` — do not plug a live PC/charger into `J1` while `JP1 = 2–3`). Close the insulated enclosure before applying `230 V AC`.
   - In `2–3` (`AMP_HOST`), `U6` (`AP2112K-3.3`) is physically disconnected (**`0.00 µA` 24/7 standby loss**), `U8` (`LM66200DRLR`) feeds `+3V3` from `IRM-03-3.3` with only `~14 mV` drop at `350 mA` TX peaks, and `U4` (`TPS61023DRLR`) + `U9` (`AP2151WG-7`) supply `500 mA` current-limited, reverse-blocking `5.06 V` USB `VBUS` to `J1` whenever `GPIO 14` energizes `K1`.

---

## 4. Ordering PCBA at JLCPCB (`hardware/usb_amp_control_pcb/jlcpcb/`)

1. Upload **`jlcpcb/gerbers.zip`** (`130.0 × 85.0 mm`, 2 layers, `1.6 mm` FR-4, `1 oz` Cu).
2. Enable **PCB Assembly** → **Top Side Only (`Economic PCBA`)**.
3. Upload **`jlcpcb/bom.csv`** and **`jlcpcb/cpl.csv`**.
4. In JLCPCB's **3D Component Placement Viewer**, visually confirm Pin-1 dots / polarity marks on polarized parts (`U7` antenna overhanging top edge, `J1` USB-C mouth facing bottom edge, `U4` `SOT-563`, `U5` `SOT-23-6`, `U6` & `U9` `SOT-23-5`, `U8` `SOT-583-8`, `Q1` `SOT-23`, `U1–U3` `EL817S1` Pin-1 bottom-right, `D2` cathode bar, and `LED1`).
