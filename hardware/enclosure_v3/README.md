# UsbAmpControl Rev 3.0 — 3D-Printable Compact Enclosure (Bambu Lab P2S / PETG or ASA)

Compact parametric 3-part support-free enclosure designed in **SolidCraft** for the **UsbAmpControl Rev 3.0** (`98.0 × 56.0 × 1.6 mm`, 4-layer 5 V SELV relay-less) PCB, printed flat on a **Bambu Lab P2S** (`0.4 mm` nozzle) in **PETG** or **ASA** (recommended over PLA to withstand warm temperatures behind Hypex FusionAmp plate amplifiers).

## Files

| File | Description |
| :--- | :--- |
| `usb_amp_control_enclosure_v3_p2s_petg.3mf` | Ready-to-slice **2-color** Bambu Studio project (`Bambu Lab P2S 0.4 nozzle`, `Textured PEI Plate` `70 °C`, `0.20mm Standard @BBL P2S`, `2×` `Bambu PETG HF @BBL P2S 0.4 nozzle` [Slot 1 `#24282E` dark enclosure + Slot 2 `#F2F4F7` crisp white flush lid legends], 4 walls, 4 top/bottom layers, 20% gyroid infill, `arachne`, `only_one_wall_first_layer=1`, `initial_layer_line_width=0.38 mm`, `initial_layer_speed=25 mm/s`, `first_layer_print_sequence=[2,1]` [legends first], `enable_support=0`, `outer_only` brim with `≥ 21 mm` part spacing, `0.10 mm` elephant-foot compensation, prime tower enabled, **3 filament swaps total** on Layers 1–3 only) |
| `usb_amp_control_enclosure_v3.sc` | Native parametric SolidCraft CAD source (`4` closed B-Rep bodies: `Base`, `Lid`, `Lid_Text`, `Button_Cap`) |
| `usb_amp_control_enclosure_v3.step` | Assembled 4-body exact B-Rep STEP export (`Base`, `Lid`, `Lid_Text`, `Button_Cap`) |
| `usb_amp_control_v3_base.step` | Print-oriented STEP laid flat on bottom face (`Z = 0..22.5 mm`, clean smooth side walls, `4×` flush `DIN 7991` bottom `M3` countersinks) |
| `usb_amp_control_v3_lid.step` | Print-oriented 2-body STEP (`Lid` + flush `Lid_Text` inlay) laid upside-down on top face (`Z = 0..22.3 mm`, `Lid_Text` at `Z = 0..0.60 mm` with `3×` `0.40 mm` white PETG LED diffuser windows, continuous `2.0 mm` interlocking lip, `3×` opaque LED light chimneys, and `4×` vertical corner insert pillars facing up) |
| `usb_amp_control_v3_button_cap.step` | Print-oriented STEP laid flat on front face (`Z = 0..10.7 mm`, `Ø5.20 mm` flush shaft flaring at `45°` to `Ø6.80 mm` captive rear flange) |

## Key Mechanical Specs

- **External Envelope:** **`122.0 × 72.0 × 25.5 mm`** (`~224 cm³` — **59% smaller volume** than Rev 2.4's `134 × 88 × 46 mm` mains-relay enclosure; uniform `3.0 mm` walls/floor/lid, `R = 4.0 mm` vertical corners, `1.0 mm` top & bottom `45°` perimeter chamfers).
- **Zero-Overhang Printability (`enable_support=0`):** All 3 parts print flat on `Z = 0` with no supports (`4×` `45°` bottom `DIN 7991` countersinks in `Base`, `4×` vertical corner pillars + upward-opening U-notched `J3` upper bezel skirt + `3×` vertical LED light chimneys on `Lid`, floor-supported `J3` lower baffle and `SW2` West guide block, 4-sided `45°` chamfered trigger pocket & `45°` USB lead-in bevels, `45°` internal captive `Button_Cap` seat, short `≤ 16.6 mm` USB bridges).
- **Heat-Set Inserts (`8×`):** Ruthex `RX-M3x5.7` / CNC Kitchen `M3 Standard` (`M3 × 5.7 mm`, `OD 4.6 mm`) in `Ø4.0 × 7.0 mm` blind pilot holes:
  - `4×` in `Base` `Ø8.0 mm` PCB standoffs (`7.0 mm` tall, `90.0 × 48.0 mm` pattern matching `H1`–`H4`, leaving **`3.0 mm`** solid unbroken floor beneath the inserts and `8.9 mm` vertical headroom from PCB top to the `Lid` lip).
  - `4×` in `Lid` `Ø8.0 × 19.3 mm` vertical corner pillars at `(±53.8, ±28.8) mm` (`0.80 mm` lateral air gap outside the `98.0 mm` PCB, `0.20 mm` clamping gap above `Base`'s `3.0 mm` floor so the lid seats dead-flush, and **`15.3 mm`** solid PETG behind each insert to prevent any heat-set dimpling on the visible top surface).
- **Hidden Bottom Fasteners (`Base`):** `4×` flush `DIN 7991 / ISO 10642` `M3` countersinks (`Ø3.4 / Ø6.4 mm`, `90°`, `1.5 mm` solid bearing wall) on the underside of `Base` at `(±53.8, ±28.8) mm`, keeping the top face completely seamless and screw-free.
- **Port & Component Features (Layout B — Single-Edge Rear Cable Harness):**
  - **South (Rear) Wall — All 5 Cables Parallel (Straight Slide-In PCB Assembly, Clean Smooth Exterior):**
    - **`J3` (`power_input` `5 V` USB-C In):** Two-step light-tight plug-relief bezel centered at `x = -36.0 mm`, `Z = 13.25 mm` — `14.0 × 8.0 mm` (`R = 2.8 mm`) outer boot pocket through the `3.0 mm` South wall with a continuous `0.80 mm` `45°` outer lead-in chamfer (`1.10 mm` flat outer land / `2.70 mm` solid core web to `J1`) backed by a floor-supported `Base` lower baffle (`Z = 3.0..9.8 mm` at `Y = -33.00 mm`) and a seamless `2.00 mm`-thick `Lid` downward U-arch baffle skirt flush with `LidLip_South` (`1.0 mm` `45°` NW back-edge relief for `H2` screw clearance, `4.65 mm` East leg, `9.70 × 3.90 mm`, `R = 1.6 mm`, `0.38 mm` shell clearance at `Y = -32.80 mm`). Tall overmolds (`> 6.86 mm`) stop at `Base_J3_LowerBaffle` (`0.30 mm` setback ahead of `J3`'s mouth), while standard overmolds (`≤ 6.86 mm`) clear it to `Lid_J3_UpperBaffle` (`0.10 mm` setback, `6.55 mm` blade engagement).
    - **`J1` (`speaker` USB Host):** Two-step counterbored bezel centered at `x = -18.0 mm`, `Z = 14.65 mm` — `16.6 × 9.2 mm` (`R = 1.5 mm`, `2.20 mm` deep) outer boot pocket with a continuous `0.80 mm` `45°` outer lead-in chamfer stepping down to a `0.80 mm`-thick inner bezel wall (`15.2 × 6.8 mm`, `R = 0.6 mm`, `0.30–0.40 mm` clearance around `J1`'s metal shell) that conceals the PCB edge and interior gaps.
    - **`J8`–`J10` (`I` / `II` / `III` 12V Triggers):** `1.30 mm` thin recessed panel (`46.0 × 12.4 mm` outer opening tapering via `1.70 mm` `45°` chamfers on all 4 sides to a `42.6 × 9.0 mm` flat nut-seating face) + `3× Ø6.4 mm` holes at `14.8 mm` pitch (`x = +5.5, +20.3, +35.1 mm`, `Z = 14.60 mm`) for `Lumberg 1503 17` M6 knurled nuts.
  - **West Wall (`wifi` BOOT / Wi-Fi Button, Cable-Free):** Floor-supported internal guide block with `Ø5.60 mm` bore + `45°` captive internal seat (`Ø7.80 mm`) holding the flush `Button_Cap` (`Ø5.20 / Ø6.80 mm`, `10.70 mm` long, `0.10 mm` pre-travel clearance to `SW2` plunger tip).
  - **North Wall (Front, Cable-Free):** `9.70 mm` internal clearance behind the PCB North edge (**`3.45 mm` free air** past the `6.25 mm` overhanging `ESP32-S3-WROOM-1` PCB Wi-Fi antenna).
  - **Screw-Free Interlocking 2-Color Lid (`Lid` + `Lid_Text`):** Seamless `3.0 mm` top plate (no visible screw heads), continuous `2.0 × 2.0 mm` interlocking perimeter lip (`0.20 mm` radial clearance to `Base` inner walls, merging tangentially into the `4×` corner pillar roots and integrated `J3` U-arch rear baffle skirt), **`3×` flush trigger LED diffuser windows + light chimneys** (`Ø3.4 mm` flush `#F2F4F7` white PETG discs thinned to `0.40 mm` [2 layers] over coaxial `Ø5.2 mm` OD / `Ø2.8 mm` ID dark chimneys reaching `0.60 mm` above `D6–D8` at `X = +5.5, +20.3, +35.1 mm`, `Y = -15.2 mm` — zero cross-bleed, zero extra parts), and **flush `0.60 mm`-deep (3-layer) 2-color top-face port icons & Roman numerals** tuned for a `0.4 mm` nozzle and aligned cleanly on the corner pillar axes (South `Y = -28.8 mm`: Google Material **`power_input`** [`9.5 × 3.0 mm`, `1.00 mm` bars/gaps], Google Material **`speaker`** [`7.4 × 10.0 mm`, centered `0.80 mm` north at `Y = -28.0 mm` (`2.00 mm` chamfer margin), `1.20 mm` side walls, `1.00 mm` woofer ring/margins, `Ø2.0 mm` tweeter, `Ø3.0 mm` woofer cone], and `Arial Bold` `5.0 mm` **`I`**, **`II`**, **`III`** [`0.83 mm` stroke]; West `X = -53.8 mm`: Google Material **`wifi`** [`8.2 × 6.2 mm`, `~1.04 mm` arcs/gaps]). Printing face-down on the Textured PEI Plate requires only **3 filament swaps total** (Layers 1–3; `~80.0 g` body + `~1.7 g` inlay, `~2 h 35 min`).

## Fastener BOM (Identical Kit to Rev 2.4)

| Qty | Fastener | Purpose |
| :-: | :--- | :--- |
| `8` | `M3 × 5.7 mm` brass heat-set inserts (`OD 4.6 mm`, Ruthex `RX-M3x5.7` / CNC Kitchen) | `4×` `Base` PCB standoffs + `4×` `Lid` corner pillars |
| `4` | `M3 × 6 mm` stainless steel pan/button/socket head screws (`DIN 7985` / `ISO 7380-1` / `DIN 912`) | Fasten Rev 3.0 PCB to `H1`–`H4` standoffs *(use bare screw heads without steel washers, especially at `H4` beside `J10.T`)* |
| `4` | `M3 × 8 mm` stainless steel countersunk screws (`DIN 7991` / `ISO 10642`) | Fasten `Lid` from underneath through `Base` bottom countersinks |

## Assembly Sequence

1. **Print:** Open `usb_amp_control_enclosure_v3_p2s_petg.3mf` in Bambu Studio, map Filament 1 (body) and Filament 2 (contrasting flush lid legends) to your AMS slots using **PETG** (default `Bambu PETG HF` profile included) or **ASA** (`enable_support=0`), and slice/print. Remove the outer brim cleanly after cooling.
2. **Heat-Set Inserts (`8×`):** Press `4×` `M3 × 5.7 mm` brass inserts flush into the `Base` PCB standoffs and `4×` flush into the tips of the `Lid` corner pillars.
3. **Install `Button_Cap` & PCB:** Slide `Button_Cap` (narrow `Ø5.20 mm` end first) into the internal West-wall seat until flush with the outer face. Unscrew the `3×` knurled M6 nuts from `J8`–`J10`, insert the Rev 3.0 PCB South-edge-first through the `3× Ø6.4 mm` trigger holes, drop it onto the `4×` standoffs (capturing `Button_Cap` cleanly against `SW2`'s plunger), fasten with `4× M3 × 6 mm` screws (no washers), and thread the `3×` knurled nuts back onto `J8`–`J10` externally.
4. **Close Lid:** Seat `Lid` onto `Base` (the continuous interlocking lip and `4×` corner pillars align the perimeter cleanly), flip the enclosure over, and fasten from the bottom with `4× M3 × 8 mm` flush countersunk screws.

See [BOM.md](../usb_amp_control_pcb_v3/BOM.md) for the Rev 3.0 PCB bill of materials and JLCPCB ordering instructions.
