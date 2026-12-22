# UsbAmpControl Rev 3.0 — Relay-less 5 V USB-C Hybrid PCBA Bill of Materials & Assembly Guide

- **Project:** `usb_amp_control_pcb_v3` (**Rev `3.0`**, KiCad `10.0.8`)
- **Board Dimensions:** **`98.0 mm × 56.0 mm`** (`x = 20.0..118.0 mm`, `y = 20.0..76.0 mm`; **24% smaller area** vs Rev 2.4's `100.0 × 72.0 mm`, inside JLCPCB's `≤ 100 × 100 mm` base tier), **4-layer FR-4** (`1.6 mm` JLCPCB **`JLC04161H-7628`** stackup: `F.Cu` `1 oz` / `0.2104 mm` prepreg `Er ≈ 4.4` / `In1.Cu` `0.5 oz` solid SELV `GND` / `1.065 mm` core / `In2.Cu` `0.5 oz` SELV power trunks + `GND` / `0.2104 mm` prepreg / `B.Cu` `1 oz`, Green soldermask, HASL (with lead) or Lead-Free HASL / ENIG).
- **Architecture (100% Low-Voltage `5 V` SELV — Zero Mains Circuitry):**
  - Eliminates all `230 V AC` components (`IRM-03-5`, `G2RL-2-ASI-DC5` relay, fuse holder, `TMOV`, Fastons, IEC inlet/outlet, HV creepage slots). Master & linked Slave Hypex FusionAmp speakers are shut down via USB standby (`OUT 0x08 0x00`) and woken via a crisp `0 V → 5 V` `VBUS` rising edge driven by `U9` (`TPS2553DBVR` on `GPIO 21`, locally decoupled by `C23 = 100 nF` at `2.37 mm` and discharged to `< 10 mV` in `150 ms` by `R20 = 1 kΩ`).
  - **Layout B — Single-Edge Rear Cable Harness:** All `5` external cables exit parallel along the **South** edge (`y = 76.0 mm`: `J3` USB-C `5 V` In at `x = 33.0`, `J1` USB-A Host at `x = 51.0` [`18.0 mm` pitch / `6.33 mm` shell gap], `≥ 8.88 mm` isolation moat, `J8–J10` `3×` `3.5 mm` 12 V triggers at `14.8 mm` pitch), keeping the **North** edge (`ESP32-S3` Wi-Fi PCB antenna overhang) 100% opposite all cables and the **West** edge (`SW2` recessed `BOOT/WIFI` button) completely cable-free.
  - **Factory Pre-Assembled (`F.Cu` Single-Sided Standard PCBA at JLCPCB):** All **`63` components** (`61` SMD + `2` THT `J1` & `SW2`; `27` unique LCSC feeders: **`13` `\$0`-feeder Basic** + **`14` Extended**; `0` bottom-side parts; `0` hidden BOM designators; `≥ 0.200 mm` copper clearance everywhere) arrive pre-soldered from JLCPCB via `jlcpcb/{gerbers.zip, bom.csv, cpl.csv}`. *(JLCPCB requires **Standard PCBA** when pre-assembling `U7` `ESP32-S3-WROOM-1-N16R8`, which also enables factory assembly of `J3`, `J1`, and `SW2`.)*
  - **Home-Soldered Through-Hole (`THT`):** Only **`3` large-pitch THT trigger jacks** (`J8–J10` `3×` Lumberg `1503 17` `3.5 mm` panel/PCB jacks) are soldered at home.
- **`5 V` USB-C Power Input & Protection Stage (`J3` → `D1` → `C1` → `U10` → `U8` → `U4` / `U9`):**
  - **`J3` (`TYPE-C-31-M-17`, `C283540`) + `R21/R22` (`2× 5.1 kΩ` `CC1`/`CC2`):** Standard `5 V` sink negotiation on any USB-A-to-C or USB-C-to-C PD charger (including e-marked cables).
  - **`D1` (`SMF12A`, `C123800`) + `C1` (`1 µF` `50 V X7R`):** Placed directly upstream of `C1` and `U10.4` on `F.Cu` (`0` vias). `V_RWM = 12.0 V` (`≤ 2.5 µA` max at `12 V`, `≪ 1 µA` at `5.5 V`), `V_BR = 13.3–14.7 V`, `V_C ≤ 19.9 V < 21 V` `U10` abs max — survives sustained rogue `9 V` / `12 V` adapters continuously with zero TVS avalanche heating while clamping transient ESD/hot-plug surges cleanly below `U10`'s `21 V` rating. Keeps USB-C plug-in input capacitance at `1 µF` (`≪ 10 µF` USB-C §4.4.2 inrush spec).
  - **`U10` (`TI TPS259631DDAR`, `C2155778`, `2.7–19 V` rec / `21 V` abs max, Auto-Retry, `193 µA` typ `I_Q`):**
    - `R24 = 33 kΩ` / `R25 = 5.1 kΩ` / `R26 = 10 kΩ` ladder sets **`V_UVLO = 3.82 V`** and **`V_OVLO = 5.77 V`** (`1.3 µs` fast cutoff — protects `6.0 V` abs-max `U8` `LM66200` and `U4` `TLV62569` against hot-plug ringing and sustained rogue adapters up to `12 V` DC; `EN/UVLO` stays `≤ 3.77 V < 6.0 V` rec at `12 V`).
    - `R27 = 1 kΩ` sets precision active current limit **`I_LIM = 0.92 A`** (`905 / 1000 + 0.015 A`) with thermal shutdown & auto-retry (safe inside a non-FR PETG/ASA enclosure on `3 A / 15 W` USB-C PD chargers; eliminates discrete PTC fuse).
    - `C17 = 100 nF` on `dV/dT` sets **`0.42 V/ms`** (`11.9 ms` soft-start → only `19 mA` inrush into `45 µF` downstream capacitance `C15` + `C22` + `C11`).
  - **Total Active Load Budget:** `~60 mA` avg (`~260 mA` brief Wi-Fi TX burst) MCU/Wi-Fi + `~55–90 mA` USB Host `VBUS` (`U9` hard-limited `154–209 mA`) = **`~115–150 mA` nominal / `~380 mA` transient peak** vs `920 mA` `U10` limit (works cleanly on any `5 V / ≥ 500 mA` EU CoC Tier 2 USB adapter).
- **Verified Electrical, RF & Isolation Metrics (`0` ERC / `0` DRC / `0` Unconnected / `0` Schematic-Parity Warnings):**
  - **`SELV ↔ 12 V` Trigger Galvanic Isolation:** **`8.030 mm`** minimum pad-to-pad clearance (`U1.1 ↔ U1.4`, `U2`, `U3`; `8.88 mm` `J1.SH ↔ J8.R`), enforced `≥ 7.7 mm` across all layers by `trigger_to_selv_clearance` + `trigger_to_netless_pad` in `usb_amp_control_pcb_v3.kicad_dru`, with L-shaped 4-layer copper-free isolation zone (`x > 60.0 mm && y > 42.3 mm`) and stripped inner annular rings on `J8–J10`.
  - **4-Layer RF, Buck & `90 Ω` USB Layout:** `ESP32-S3-WROOM-1-N16R8` PCB antenna overhangs the North edge (`y < 20.0 mm`, `6.25 mm` to `y = 13.75 mm`) with an explicit 4-layer keepout; `USB_D−` (`36.38 mm`) / `USB_D+` (`34.90 mm`) runs **100% on `F.Cu` (`0.25 mm` width / `0.25 mm` gap ≈ `93–95 Ω`, `0` vias, `0` plane splits)** directly above solid unbroken `In1.Cu` `GND` (`0.2104 mm` prepreg); `U4` `/BUCK_SW` is a **`3.96 mm` `0`-via `F.Cu` stub** (`L1` directly adjacent to `U4.3`) with `/BUCK_FB` completely outside the switching loop (`C11 ↔ U4.4` `2.85 mm`).

---

## 1A. Factory Pre-Assembled `F.Cu` Standard PCBA Parts (`jlcpcb/bom.csv` & `jlcpcb/cpl.csv` — `63` Placements, `27` Feeders: `13` Basic + `14` Extended)

| Ref | Qty | Value / Comment | KiCad Footprint | Manufacturer & MPN | LCSC Part # | JLCPCB Tier | Circuit Function |
| :--- | :-: | :--- | :--- | :--- | :---: | :---: | :--- |
| `U7` | 1 | `ESP32-S3-WROOM-1-N16R8` | `usb_amp_control_local:ESP32-S3-WROOM-1_Edge` | Espressif `ESP32-S3-WROOM-1-N16R8` (`16 MB` Flash, `8 MB` Octal PSRAM) | **`C2913202`** | Extended | Wi-Fi + Native USB-OTG Host MCU (`IO14` & `IO35–37`/`IO3/45/46` `NC`; `IO13` = `/VBUS_FLT_N`, `IO21` = `/VBUS_EN`) |
| `U10` | 1 | `TPS259631DDAR` | `Package_SO:TI_SO-PowerPAD-8` | Texas Instruments `TPS259631DDAR` (`2.7–19 V`, `21 V` abs max, Auto-Retry eFuse, `193 µA` `I_Q`) | **`C2155778`** | Extended | USB-C `5 V` input eFuse/OVP (`UVLO = 3.82 V`, `OVLO = 5.77 V`, `I_LIM = 0.92 A`, `11.9 ms` `dV/dT` soft-start) |
| `U8` | 1 | `LM66200DRLR` | `Package_TO_SOT_SMD:SOT-583-8` | Texas Instruments `LM66200DRLR` (`1.6–5.5 V`, `2.5 A`, `40 mΩ` Dual Ideal Diode) | **`C3235556`** | Extended | Automatic `5 V` power mux (`VIN1 = /+5V_USB_IN`, `VIN2 = /VBUS_FLASH` → `/+5V_SYS`; true reverse-current blocking) |
| `U4` | 1 | `TLV62569DBVR` | `Package_TO_SOT_SMD:SOT-23-5` | Texas Instruments `TLV62569DBVR` (`2.5–5.5 V` in, `2 A`, `1.5 MHz`, `35 µA` typ `I_q` PFM Sync Buck) | **`C141836`** | Extended | Primary `/+5V_SYS → +3V3` (`3.327 V`) system buck regulator |
| `L1` | 1 | `2.2uH_4.5A` | `Inductor_SMD:L_Changjiang_FXL0420` | Cjiang `FXL0420-2R2-M` (`2.2 µH ±20%`, `Isat = 5.0 A`, `Irms = 4.5 A`, shielded alloy) | **`C167206`** | Extended | Shielded buck inductor for `U4` |
| `U9` | 1 | `TPS2553DBVR` | `Package_TO_SOT_SMD:SOT-23-6` | Texas Instruments `TPS2553DBVR` (Adjustable Current-Limit Switch, Active-High `EN`, Reverse-Blocking) | **`C55266`** | Extended | `154–209 mA` (`179 mA` typ via `R16 = 150 kΩ`) USB Host `VBUS` wake/power switch (`EN` → `GPIO 21`, `FAULT#` → `GPIO 13`) |
| `U5` | 1 | `USBLC6-2SC6` | `Package_TO_SOT_SMD:SOT-23-6` | STMicroelectronics `USBLC6-2SC6` | **`C7519`** | **Basic** | Low-capacitance flow-through ESD protection on `USB_D+`, `USB_D-`, and `VBUS_USB` |
| `J3` | 1 | `TYPE-C-31-M-17` | `usb_amp_control_local:USB_C_Receptacle_HRO_TYPE-C-31-M-17` | Korean Hroparts Elec `TYPE-C-31-M-17` (6-pin power-only USB-C receptacle, 4× THT shield stakes) | **`C283540`** | Extended | `5 V` USB-C power input (pre-assembled with Standard PCBA) |
| `J1` | 1 | `902-131A1011D10100` | `usb_amp_control_local:USB_A_JingExtension_902-131A1011D10100_Horizontal` | Jing Extension `902-131A1011D10100` (horizontal THT USB 2.0 Type-A host receptacle) | **`C2345`** | Extended | USB-A Host port (`x = 51.0, y = 64.14`, shield pegs `y = 66.85`, mouth `+1.00 mm` proud of `y = 76.0 mm`; Standard PCBA THT) |
| `J2` | 1 | `ESP-Prog-2_DC3-6P` | `usb_amp_control_local:IDC-Header_2x03_P1.27mm_Vertical_SMD_DC3-6P` | hanxia `HX JN1.27-2x3 TP H4.9` (`2×3` `1.27 mm` Shrouded Keyed SMD Box Header) | **`C42372553`** | Extended | Direct `ESP-Prog-2` `PROG` ribbon header (`1=EN, 2=VDD/5V, 3=TXD, 4=GND, 5=RXD, 6=IO0`) |
| `U1`, `U2`, `U3` | 3 | `EL817S1(C)(TU)-F` | `Package_DIP:SMDIP-4_W9.53mm_Clearance8mm` | Everlight `EL817S1(C)(TU)-F` (`SMD-4` gull-wing, `5000 Vrms`, CTR `200–400%`) | **`C2912100`** | Extended | Galvanically isolated `12 V` trigger optocouplers (`-> GPIO 1, 2, 42`, `8.03 mm` isolation barrier) |
| `SW1` | 1 | `TS-1187A (RST)` | `Button_Switch_SMD:SW_Push_1P1T_XKB_TS-1187A` | XKB `TS-1187A-B-A-B` (`5.1 × 5.1 × 1.5 mm` SMD tactile) | **`C318884`** | Extended | Internal `EN` hardware reset pushbutton (through `R18 = 100 Ω` surge limiter) |
| `SW2` | 1 | `GT-TC101A-H055-L1` | `usb_amp_control_local:SW_Push_RightAngle_GSwitch_GT-TC101A-H055-L1` | G-Switch `GT-TC101A-H055-L1` (right-angle THT tactile switch, `CH = 4.0 mm`, `H = 5.5 mm`) | **`C19725386`** | Extended | West-edge recessed `BOOT/WIFI` button (`x = 23.15, y = 34.5`, plunger `+1.20 mm` proud of `x = 20.0 mm`; Standard PCBA THT) |
| `D1` | 1 | `SMF12A` | `Diode_SMD:D_SOD-123F` | MDD `SMF12A` (`12.0 V` standoff, `V_BR = 13.3–14.7 V`, `V_C = 19.9 V`, `200 W` uni TVS, `SOD-123FL`) | **`C123800`** | Extended | USB-C `VBUS_RAW` ESD/surge clamp (survives continuous `≤ 12 V` rogue bricks, clamps surges `< 21 V` `U10` max) |
| `D3`, `D4`, `D5` | 3 | `1N4148WS` | `Diode_SMD:D_SOD-323` | CJ `1N4148WS` (`75 V / 150 mA`, `SOD-323`) | **`C2128`** | **Basic** | Reverse-polarity clamp (`≤ 0.75 V`) across `D6–D8` + `U1–U3` series pairs |
| `D6`, `D7`, `D8` | 3 | `KT-0805G` (`Emerald Green`) | `LED_SMD:LED_0805_2012Metric` | Hubei KENTO Elec `KT-0805G` (`520–525 nm`, `V_f ≈ 2.8 V`, `0805`) | **`C2297`** | **Basic** | Hardware trigger `I`–`III` indicator LEDs in series with `U1–U3` (`2.42 mA` @ `12 V`, zero MCU power; aligned under `Lid` light chimneys) |
| `C3, C7, C11, C13, C15` | 5 | `22uF` (`25 V X5R 1206`) | `Capacitor_SMD:C_1206_3216Metric` | Samsung `CL31A226KAHNNNE` (`22 µF`, `25 V`, `X5R`, `1206`) | **`C12891`** | **Basic** | Low-derating bulk MLCC bank (`C15` `/+5V_USB_IN`; `C11` `U4` VIN; `C13`/`C3` `+3V3`; `C7` `VBUS_USB`) |
| `C2, C4, C5, C8, C12, C17–C20, C23` | 10 | `100nF` (`100 V X7R 0805`) | `Capacitor_SMD:C_0805_2012Metric` | Samsung `CL21B104KCFNNNE` (`100 nF`, `100 V`, `X7R`, `0805`) | **`C28233`** | **Basic** | Local HF decoupling (`/+5V_USB_IN`, `U7`, `U4`, `U9.1` `C23`, `J1`), `U10` `dV/dT` soft-start (`C17`), and `1 ms` RC trigger filter (`C18–C20`) |
| `C1, C6, C9, C22` | 4 | `1uF` (`50 V X7R 0805`) | `Capacitor_SMD:C_0805_2012Metric` | Samsung `CL21B105KBFNNNE` (`1 µF`, `50 V`, `X7R`, `0805`) | **`C28323`** | **Basic** | `C1`: USB-C `VBUS_RAW` (`≤ 10 µF` inrush spec); `C6`: `EN` POR delay; `C9`: `/VBUS_FLASH`; `C22`: `/+5V_SYS` |
| `C21` | 1 | `22pF` (`50 V C0G 0805`) | `Capacitor_SMD:C_0805_2012Metric` | Samsung `CL21C220JBANNNC` (`22 pF`, `50 V`, `C0G/NP0`, `0805`) | **`C1804`** | **Basic** | `U4` (`TLV62569`) feed-forward phase-lead capacitor across `R14` |
| `R5, R7, R9–R11, R17, R19, R26` | 8 | `10k` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F1002T5E` (`10 kΩ ±1%`, `1/8 W`) | **`C17414`** | **Basic** | Trigger pull-ups (`R5/7/9`), `EN`/`IO0`/`FAULT#` pull-ups (`R10/11/17`), `VBUS_EN` pull-down (`R19`), `U10` `OVLO` lower (`R26`) |
| `R4, R6, R8` | 3 | `3.3k_1/4W` (`1% 1206`) | `Resistor_SMD:R_1206_3216Metric` | FH `RS-06K3301FT` (`3.3 kΩ ±1%`, `1/4 W` `1206`) | **`C140029`** | Extended | Derated `12 V` trigger LED + optocoupler current limiters (`6–24 V` safe, `2.42 mA` @ `12 V`) |
| `R21, R22, R25` | 3 | `5.1k` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F5101T5E` (`5.1 kΩ ±1%`, `1/8 W`) | **`C27834`** | **Basic** | `R21`/`R22`: USB-C `CC1`/`CC2` sink pull-downs; `R25`: `U10` `UVLO`→`OVLO` ladder mid resistor |
| `R14, R16` | 2 | `150k` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F1503T5E` (`150 kΩ ±1%`, `1/8 W`) | **`C17470`** | **Basic** | `R14`: `U4` upper FB divider (`3.327 V`); `R16`: `U9` `ILIM` set (`154–209 mA`) |
| `R15, R24` | 2 | `33k` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F3302T5E` (`33 kΩ ±1%`, `1/8 W`) | **`C17633`** | **Basic** | `R15`: `U4` lower FB divider; `R24`: `U10` `UVLO/OVLO` upper ladder resistor |
| `R20, R27` | 2 | `1k` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F1001T5E` (`1 kΩ ±1%`, `1/8 W`) | **`C17513`** | **Basic** | `R20`: `/VBUS_USB` bleeder (`< 10 mV` in `150 ms` for crisp VBUS wake); `R27`: `U10` `ILM` (`0.92 A`) |
| `R18` | 1 | `100R` (`1% 0805`) | `Resistor_SMD:R_0805_2012Metric` | UNI-ROYAL `0805W8F1000T5E` (`100 Ω ±1%`, `1/8 W`) | **`C17408`** | **Basic** | `SW1`/`J2.1` reset contact surge limiter in series with `C6` |
| `FID1`, `FID2` | 2 | *(Optical Fiducials)* | `Fiducial:Fiducial_1mm_Mask2mm` | Bare copper optical alignment marks on `F.Cu` | — | — | Excluded from BOM & CPL (`in_bom = no`, `exclude_from_pos_files = yes`) |

---

## 1B. Home-Soldered Through-Hole (`THT`) Parts (`3` Trigger Jacks — Skipped by JLCPCB PCBA)

| Ref | Qty | Value / Function | KiCad Footprint | Recommended Part / MPN | Key Rating / Notes |
| :--- | :-: | :--- | :--- | :--- | :--- |
| `J8`, `J9`, `J10` | 3 | `3.5 mm` Threaded Panel/PCB Trigger Jack + Nut | `usb_amp_control_local:Jack_3.5mm_Lumberg_1503_09_Horizontal` | **Lumberg `1503 17`** (Conrad `#1400660`, UL 94 V-0 PC cover) | South-East edge (`x = 74.5, 89.3, 104.1 mm`, `14.8 mm` X-pitch, `y = 76.0 mm`, `rot = 270°`), collars overhanging South; `remove_unused_layers yes` |
| `H1`–`H4` | 4 | `M3` Non-Plated Mounting Holes | `usb_amp_control_local:MountingHole_3.2mm_M3_Hardware` | `M3` standoffs (**`90.0 × 48.0 mm`** hole pattern) | `(24.0, 24.0)`, `(24.0, 72.0)`, `(114.0, 24.0)`, `(114.0, 72.0) mm` (`3.20 mm` NPTH; use bare `M3` SHCS or nylon screws without metal washers, especially at `H4` beside `J10.T` [`5.53 mm` center / `4.23 mm` pad-edge clearance]) |

---

## 2. Bench Flashing (`J2` `ESP-Prog-2`) & Normal Operation

1. **Initial Flash via `ESP-Prog-2` (`J2`):**
   - Set `ESP-Prog-2` `JP1 = 5V` and `JP3 = ON`; plug the `2×3` `1.27 mm` ribbon directly into `J2` (`5V PROG`, keying notch South).
   - With `J3` (USB-C) unplugged, `U8` (`LM66200`) powers `U4` → `+3V3` cleanly while blocking reverse current into `U9` (`TPS2553`) and `U10` (`TPS259631`).
   - Live UART debugging with BOTH `J2` and `J3` connected simultaneously is safe because `U8` provides true ideal-diode reverse-current blocking and there is zero `230 V AC` on the board.
2. **Normal Operation:**
   - Power `J3` from any standard `5 V` EU CoC Tier 2 / DoE Level VI USB-C wall charger (or an existing always-on USB port).
   - Connect `J1` (USB-A Host) to the Master Hypex FusionAmp USB Mini-B port, and optional `12 V` trigger cables to `J8–J10` (`TRIG 1–3`).

---

## 3. Ordering PCBA at JLCPCB (`hardware/usb_amp_control_pcb_v3/jlcpcb/`)

1. Upload **`jlcpcb/gerbers.zip`** (**`98.0 × 56.0 mm`**, **4 layers**, `1.6 mm` FR-4, **`JLC04161H-7628`** stackup, `1 oz` outer / `0.5 oz` inner Cu, **Green** soldermask [lowest cost on 4-layer], **HASL (with lead)** [lowest cost for DIY] or **LeadFree HASL** / **ENIG**).
2. Enable **PCB Assembly** → **Top Side Only (`Standard PCBA`)** (`63` placements = `61` SMT + `2` THT [`J1`, `SW2`], `27` feeders: `13` Basic + `14` Extended). *(JLCPCB requires **Standard PCBA** for `U7` `ESP32-S3-WROOM-1-N16R8`, which also covers `J3`, `J1`, and `SW2`. To use **Economic PCBA** instead, uncheck `U7`, `J3`, `J1`, and `SW2` in the BOM and solder them yourself.)*
3. Upload **`jlcpcb/bom.csv`** and **`jlcpcb/cpl.csv`**.
4. **Mandatory Pre-Order Check in JLCPCB's 3D Component Placement Viewer:** All `ΔRot` and XY centroid offsets below were verified directly against EasyEDA Pro's native LCSC footprint geometry (`pro.easyeda.com`), and must still be visually confirmed in JLCPCB's 3D viewer before checkout:
   - **`U4` (`C141836`, `SOT-23-5`):** `board 0°`, `CPL 180.0°` (`ΔRot = +180°`) — 3-pin side (`1=EN, 2=GND, 3=SW`) **LEFT**, Pin-1 top-left.
   - **`U9` (`C55266`, `SOT-23-6`):** `board 180°`, `CPL 0.0°` (`ΔRot = +180°`) — Pin-1 (`IN`) **bottom-right**.
   - **`U8` (`C3235556`, `SOT-583-8`):** `board 0°`, `CPL 270.0°` (`ΔRot = +270°`) — Pin-1 (`GND`) **top-left**, pins `1–4` left column, `5–8` right column.
   - **`U5` (`C7519`, `SOT-23-6`):** `board 90°`, `CPL 0.0°` (`ΔRot = +270°`) — Pin-1 (`D−` to `J1`) **bottom-left**, Pins `1–3` South facing `J1`.
   - **`U10` (`C2155778`, `TI_SO-PowerPAD-8`):** EasyEDA `POWERPAD-SO-8_L4.9-W3.9-P1.27-LS6.0-BL-EP` puts Pin-1 bottom-left → `ΔRot = +270°` (`board 0°`, **`CPL 270.0°`**) — Pin-1 (`GND`) **top-left** (`(-2.78, -1.91)`), Pins `1–4` left, `5–8` right.
   - **`D1` (`C123800`, `SMF12A`, `D_SOD-123F`):** EasyEDA `SOD-123F_L2.8-W1.8-LS3.7-RD` puts Pin-1 (cathode) left → `ΔRot = 0°` (`board 180°`, **`CPL 180.0°`**) — cathode band (`Pin 1`, `/VBUS_RAW`) facing **EAST** toward `J3.A9`.
   - **`J3` (`C283540`, `TYPE-C-31-M-17`):** EasyEDA `USB-C-SMD_10P-P1.00-L6.8-W8.9` puts 6 SMT pins North (`+2.05 mm`) and front `SH` slots South (`-2.05 mm`), matching KiCad `y = -1.25 mm` midpoint → `ΔRot = 0°`, **`Mid Y = -71.3500mm`** (`-1.25 mm` KiCad Y-centroid offset) — USB-C receptacle mouth flush on **SOUTH** edge (`y = 76.0 mm`), 6 SMT pins facing **NORTH**.
   - **`J1` (`C2345`, `902-131A1011D10100`, THT):** `board 0°`, `CPL 0.0°`, **`Mid Y = -65.4950mm`** — shield legs centered in `(44.0, 66.85)` / `(58.0, 66.85)` holes, USB-A mouth `+1.00 mm` proud of **SOUTH** edge (`y = 76.0 mm`).
   - **`SW2` (`C19725386`, `GT-TC101A-H055-L1`, THT):** `board 270°`, `CPL 270.0°`, **`Mid X = 24.4000mm, Mid Y = -34.5000mm`** — actuator facing **WEST** (no 3D model in JLCPCB viewer; JLCPCB hand-solders to THT pads & silkscreen).
   - **`U7` (`C2913202`, `ESP32-S3-WROOM-1-N16R8`):** `board 0°`, `CPL 0.0°`, centroid `(53.5000, -30.1200) mm` — PCB antenna overhangs **NORTH** edge (`y < 20.0 mm`).
   - **`J2` (`C42372553`, `DC3-6P`):** `board 0°`, `CPL 0.0°` — keying notch facing **SOUTH** (`+Y`).
   - **`U1–U3` (`C2912100`, `EL817S1`):** `board 90°`, `CPL 90.0°` — Pin-1 (`ANODE` dot) **bottom-left** (primary pins `1/2` facing **SOUTH** toward `J8–J10`, secondary pins `3/4` facing **NORTH**).
   - **`D3–D5` (`C2128`, `1N4148WS`):** `board 270°`, `CPL 270.0°` — cathode band (`Pin 1`, `/TRIGx_ANODE`) facing **NORTH** toward `U1–U3`.
   - **`D6–D8` (`C2297`, `KT-0805G`, `LED_0805_2012Metric`):** `board 270°`, `CPL 270.0°` (`ΔRot = 0°`) — verify green cathode bar (`Pin 1`, `/TRIGx_LED_K`) faces **NORTH** toward `U1–U3` in JLCPCB's 3D viewer (flip `+180°` in JLCPCB preview only if the visual cathode mark points South).
