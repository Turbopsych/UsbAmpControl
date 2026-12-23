# ESP32-S3 Hypex Fusion Amplifier Controller (`UsbAmpControl`)

`UsbAmpControl` turns an **ESP32-S3** into a networked USB-OTG Host controller, 12V trigger supervisor, and blind listening test platform for **Hypex Fusion** series DSP plate amplifiers (e.g., FA122, FA123, FA251, FA252, FA253, FA501, FA502, FA503).

It replaces or complements the standard Hypex IR remote by speaking the native 64-byte USB HID protocol used by **Hypex Filter Design (HFD)**, exposing a fast single-page WebSocket UI at **`http://amp.local`** with zero-code **Mobile Captive-Portal Wi-Fi Onboarding**.

## Disclaimer

**Use at your own risk.** The USB HID protocol was hardware-verified against Hypex Filter Design (HFD) on both a **Hypex FA253** (3-way) and a **Hypex FA251** (1-way subwoofer) plate amplifier. Behavior may vary across other hardware or firmware revisions.

---

## Screenshots

### Main Control Dashboard (`http://amp.local`)

![UsbAmpControl Main Control Dashboard](docs/screenshots/ui-main.png)

### Preset Controls & Blind Listening Tests

| Preset Settings (Input Source, EQ & FIR) | Blind ABX Listening Test |
| :---: | :---: |
| ![Preset Settings Bottom Sheet](docs/screenshots/ui-preset-sheet.png) | ![Blind ABX Active Trial](docs/screenshots/ui-abx.png) |

### Settings, Trigger Webhooks & Diagnostics (`/settings`)

| Settings & LAN OTA | Trigger Webhooks | Diagnostics |
| :---: | :---: | :---: |
| ![Settings and LAN OTA](docs/screenshots/ui-settings.png) | ![Trigger Webhooks](docs/screenshots/ui-webhooks.png) | ![Runtime Diagnostics](docs/screenshots/ui-diagnostics.png) |

---

## Features

- **Mobile Captive-Portal Wi-Fi Onboarding (NVS-Backed):**
  - No hardcoded Wi-Fi credentials or recompilation required: on first boot (when unprovisioned), the controller opens a **`UsbAmpControl-XXXX`** Setup AP (`http://192.168.4.1/setup`) with automatic iOS/Android captive-portal pop-up, live network scan, NVS credential storage, and automatic handoff to **`http://amp.local`** (or your custom hostname). If left unprovisioned and idle for **10 minutes**, the Setup AP shuts down automatically so the MCU can enter Light Sleep (tap **`BOOT`** to reopen it for another 10 minutes).
  - Once provisioned, routine router reboots and power outages stay in low-power STA mode using all-channel RSSI-sorted roaming (`WIFI_ALL_CHANNEL_SCAN` + `WIFI_CONNECT_AP_BY_SIGNAL`), `1–30 s` reconnect backoff, and automatic STA restart after 10 minutes without an IP (never exposing an unencrypted SoftAP). To switch Wi-Fi networks later, hold the board's **`BOOT` (`GPIO 0`)** button for **5 seconds** to erase saved Wi-Fi credentials, reset power mode to `Auto`, and reopen the Setup AP (your custom mDNS hostname is preserved).
- **Real-Time WebSocket Control (`http://amp.local` / Custom Hostname):**
  - Responsive web UI gzip-compressed at build time and embedded directly into flash (`tools/gzip_asset.py` + `target_add_binary_data(..., BINARY)`, served with `Content-Encoding: gzip`) with automatic mDNS discovery (default `amp.local`, customizable via **Settings** -> **Device Name (mDNS)** or `POST /api/hostname`, `_http._tcp` port 80), a unified 3-tab `/settings` page (**Settings**, **Webhooks**, **Diagnostics**) behind the top-bar gear icon, and `Origin`/`Host` validation.
  - Multi-client real-time state synchronization across phones, tablets, and desktop browsers.
- **Full Amplifier DSP Control:**
  - **Presets (`1`–`3`):** Switch presets cleanly while preserving the current playback volume.
  - **Precision Volume (`-96.0 dB` to `+18.0 dB`):** Hardware-exact `DSP3-213` range with end-to-end `0.01 dB` (`int16_t` centi-dB) protocol resolution, `0.5 dB` fine step buttons, throttled live slider updates, Master+Slave mute-mirror synchronization on volume writes, and a default **`0.0 dB` safety soft-cap** with an explicit boost unlock toggle for `+0.0 dB` to `+18.0 dB`.
  - **Mute, HFD Device Info & Live Health Telemetry:** Instant mute toggle and live top-of-page **Device info** readout matching Hypex Filter Design (`Name`: `DSP3-213 (FusionAmp)`, `Productcode`: `FA122`–`FA503`, `FW Version`: bundle e.g. `5.83`, active `DSP filename`, amplifier & SMPS `Temperatures`, and `DSP status` with digital sample-rate lock, clipping, thermal `-6 dB` dim, and protection fault indicators).
  - **Per-Preset Input Source, EQ & FIR:** Automatic model capability detection (`0x06 0x01`) dynamically exposes valid input sources per connected amplifier (`SCAN`, `XLR`, `RCA`, `HIGH-LEVEL` on 1-way subwoofer models like `FA251`/`FA501`; `SCAN`, `XLR`, `RCA`, `SPDIF`, `AES`, `OPT`, `EXT` on 2/3-way models like `FA253` — including live readout of the auto-detected source in `SCAN` mode), independent DSP EQ toggles, and per-preset **FIR** status/bypass buttons supporting both global Input FIR and per-channel Output FIR (`FIR k/N` when partially enabled, automatically disabled when no FIR filter is uploaded to a preset or when DSP firmware lacks FIR support).
- **Unified USB VBUS Power & 12V Trigger State Machine:**
  - **Three Persisted Operating Modes:** `Auto (12V Trigger)`, `Force On`, and `Force Off` selectable directly from the Web UI and persisted in NVS (`"power_cfg"`) across reboots (a 5 s `BOOT` hold resets back to `Auto`), with live USB wake/standby, 10 s shutdown countdown, and 3 s USB settle cooldown telemetry.
  - **Hardware Protection & Crash-Loop Lockout:** Glitch-free early boot initialization and Light-Sleep pad hold on `GPIO 21` (`U9` `TPS2553DBVR` `/VBUS_EN`, sole amplifier wake/power output), **10 s trigger-loss shutdown delay**, bounded **7 s `POWERING_ON` standby wait** (ensuring `OUT 0x08 0x00` is delivered to Master & linked Slave speakers even if turned off while still waking or recovering), **3 s USB VBUS discharge & DSP standby settle cooldown** enforced on every cold power-on and abnormal/active-state reset (skipped only when an intact `RTC_NOINIT_ATTR`/`__NOINIT_ATTR` guard proves settled idle standby), and **crash-loop lockout** latching amplifier output OFF after 3 consecutive abnormal resets (clearable via the Web UI Clear button / `clear_crash_lockout`, a short `BOOT` press, or any non-crash reset such as a power cycle or OTA reboot; uptime never clears an active lockout, while 60 minutes of clean uptime resets a sub-threshold crash streak).
  - **Noise-Immune Trigger Inputs & 24/7 Low-Power Sleep:** Active-low optocoupler inputs (`GPIO 1/2/42`) combine internal pull-ups, ESP32-S3 hardware pin glitch filters, multi-sample software debouncing, and `< 1 ms` polarity-aware Light Sleep wakeup across both RTC (`GPIO 1/2`) and digital (`GPIO 42`) trigger pins (with `GPIO 26` PSRAM `SPICS1` pulled up during Light Sleep when `CONFIG_SPIRAM` is disabled):
    - **Connected Standby (`~2.5–3.2 mA` MCU datasheet estimate, plus `~140 µA` for 8 MB PSRAM on `N16R8`, Default):** FreeRTOS Tickless Automatic Light Sleep + power-gated USB-OTG Host (`USB_WRAP` FSLS analog PHY pads & peripheral clock powered down while `GPIO 21` is low) + dynamic `WIFI_PS_MAX_MODEM` (`listen_interval = 3`) keeps **`http://amp.local`** ("Force On") reachable 24/7. When the amplifier wakes, the MCU boosts to `240 MHz`, enables USB-OTG, uses `WIFI_PS_MIN_MODEM` while no Web UI client is active, and switches to `WIFI_PS_NONE` while a browser client is active.
    - **Eco Trigger Sleep (`~0.24 mA` MCU datasheet estimate, plus `~140 µA` for 8 MB PSRAM on `N16R8`, Web UI Toggle):** Optional NVS-persisted toggle (`"power_cfg"`) that suspends Wi-Fi after `60 s` in `Auto` standby and wakes immediately on any `12V` trigger (`GPIO 1/2/42`) or a tap of the `BOOT` (`GPIO 0`) button.
- **24/7 Observability & Self-Recovery:**
  - **Diagnostics Endpoint & Web UI (`/api/diag`):** Reports uptime, persistent boot/reset-reason counters, heap & per-task stack watermarks, Wi-Fi/USB recovery counters, task liveness latencies, active hostname, and flash ELF core-dump summaries without inhibiting Eco Trigger Sleep.
  - **Event-Driven Task Liveness Supervisor:** Dedicated Core 0 supervisor (`liveness`, priority 6) probes `main`, `trigger_monitor`, `usb_driver`, `usb_host`, `wifi_mgr`, and `httpd` and triggers a clean `abort()` + flash core dump if any task hangs past its deadline.
- **ESP32-Managed Blind Listening Tests (A/B & ABX):**
  - **Blind A/B Preference Test:** Timed randomized switching between two presets with server-side like tallying and per-preset listening exposure tracking.
  - **Blind ABX Identification Test:** Server-managed trials (`A`, `B`, and hidden `X`) with exact binomial cumulative *p*-value calculation.
  - **Strict Identity Masking & Pop-Free Switching:** While a blind test is running, the ESP32 redacts `preset`, `filter_name`, `current_source`, `preset_source`, `preset_offset_db`, `eq_on`, `fir_on`/`fir_loaded`/`fir_mode`/`fir_loaded_mask`/`fir_enabled_mask`, `sample_rate_khz`, `amp_temp_c`, `psu_temp_c`, `clip_active`, and `thermal_dim` from all WebSocket broadcasts, locks out 12V trigger preset overrides, and executes atomic `mute -> switch -> unmute` transitions (even on same-preset random repeats) to mask FIR/IIR reload cues.

---

## Hardware Requirements & Pinout

> [!NOTE]
> **`main` targets Rev 3.0 relay-less hardware (`GPIO 21` USB VBUS wake/standby; `GPIO 14` mains-relay control has been removed).** Do not flash `main` onto an existing **Rev 2.0–2.4** mains-relay board — use tag [`rev2-relay-final`](https://github.com/Turbopsych/UsbAmpControl/tree/rev2-relay-final) (`d8b98f7`) for the final Rev 2.x relay-compatible firmware.

1. **ESP32-S3 Controller Hardware:** The Rev 3.0 relay-less `98.0 × 56.0 mm` 4-layer 5 V SELV custom PCB ([BOM & PCBA guide](hardware/usb_amp_control_pcb_v3/BOM.md) + [3D-printed enclosure](hardware/enclosure_v3/README.md)) or an ESP32-S3 DevKit with dual USB ports / USB-OTG breakout and switchable VBUS.
2. **Hypex Fusion Plate Amplifier** connected via USB to the ESP32-S3 USB-OTG Host port (`J1`); the `0 → 5 V` VBUS rising edge wakes the Master & linked Slave amplifiers from standby, and `OUT 0x08 0x00` puts Master & Slaves cleanly back into standby before VBUS drops.
3. **(Optional) 12V Optocoupler Trigger Interface** (integrated `3×` `EL817S1(C)(TU)-F` on Rev 3.0 PCB) converting 12V preamp/AVR trigger outputs to active-low 3.3V logic.
4. **5V USB-C Power Supply** (`J3` on Rev 3.0 PCB, protected by `TPS259631` `5.77 V` OVLO eFuse + `SMF12A` TVS, feeding `LM66200` + `TLV62569` 3.3 V buck).
5. **Non-Conductive Enclosure** (plastic / 3D-printed PETG/ASA in [`hardware/enclosure_v3/`](hardware/enclosure_v3/)) — keeps the ESP32-S3 onboard PCB Wi-Fi antenna unobstructed and avoids 12V trigger ground loops on the `3.5 mm` jacks.

### Schematics, PCB & Enclosure Files

| Rev 3.0 4-Layer Relay-less PCB (`98 × 56 mm`) | Compact 2-Color 3D-Printed Enclosure (`122 × 72 × 25.5 mm`) |
| :---: | :---: |
| ![UsbAmpControl Rev 3.0 4-Layer PCB](hardware/usb_amp_control_pcb_v3/renders/pcb_3d_iso.png) | ![UsbAmpControl Rev 3.0 3D-Printed Enclosure](docs/screenshots/hardware-enclosure.png) |

| Hardware Revision | Target Firmware | Schematic & Renders | PCB, BOM & JLCPCB | 3D-Printable Enclosure |
| :--- | :--- | :--- | :--- | :--- |
| **Rev 3.0 (Current, Relay-less 5 V SELV)** | `main` | [KiCad Schematic](hardware/usb_amp_control_pcb_v3/usb_amp_control_pcb_v3.kicad_sch) · [SVG Render](hardware/usb_amp_control_pcb_v3/renders/usb_amp_control_pcb_v3.svg) · [3D Iso](hardware/usb_amp_control_pcb_v3/renders/pcb_3d_iso.png) ([Top](hardware/usb_amp_control_pcb_v3/renders/pcb_3d_top.png) / [Bottom](hardware/usb_amp_control_pcb_v3/renders/pcb_3d_bottom.png)) | [KiCad PCB](hardware/usb_amp_control_pcb_v3/usb_amp_control_pcb_v3.kicad_pcb) · [BOM & Assembly](hardware/usb_amp_control_pcb_v3/BOM.md) · [JLCPCB PCBA](hardware/usb_amp_control_pcb_v3/jlcpcb/) | [Enclosure Guide](hardware/enclosure_v3/README.md) · [STEP / CAD / `.3mf`](hardware/enclosure_v3/) |
| **Rev 2.4 (Legacy Mains-Relay)** | [`rev2-relay-final`](https://github.com/Turbopsych/UsbAmpControl/tree/rev2-relay-final) | [KiCad Schematic](hardware/usb_amp_control_pcb/usb_amp_control_pcb.kicad_sch) · [SVG Render](hardware/usb_amp_control_pcb/renders/usb_amp_control_pcb.svg) · [3D Iso](hardware/usb_amp_control_pcb/renders/pcb_3d_iso.png) ([Top](hardware/usb_amp_control_pcb/renders/pcb_3d_top.png) / [Bottom](hardware/usb_amp_control_pcb/renders/pcb_3d_bottom.png)) | [KiCad PCB](hardware/usb_amp_control_pcb/usb_amp_control_pcb.kicad_pcb) · [BOM & Assembly](hardware/usb_amp_control_pcb/BOM.md) · [JLCPCB PCBA](hardware/usb_amp_control_pcb/jlcpcb/) | [Enclosure Guide](hardware/enclosure/README.md) · [STEP / CAD / `.3mf`](hardware/enclosure/) |

### Required Hypex Amplifier Setting

> [!IMPORTANT]
> In **Hypex Filter Design (HFD)**, turn **Auto signal detect / Low-power standby OFF** on every amplifier controlled by `UsbAmpControl`. `UsbAmpControl` wakes and puts the Master + linked Slave speakers into standby deterministically via USB VBUS and `OUT 0x08 0x00`.
>
> With auto sensing enabled, Hypex `DSP3-213` firmware (verified on v5.83) can cold-start with the OLED front panel dark or frozen on the Hypex logo. Preset and volume changes then don't show up until you press `OK` on the IR remote, and the display stays like that until the amplifier is rebooted. This also happens without `UsbAmpControl` connected, and `UsbAmpControl` doesn't try to work around it.

### GPIO Assignments

| ESP32-S3 Pin | Direction / Mode | Function | Notes |
| :--- | :--- | :--- | :--- |
| `GPIO 0` | Input (`PULLUP_ENABLE`) | **Wi-Fi Reset / Wake (`BOOT`)** | Short press wakes Wi-Fi from Eco Trigger Sleep for 60 s, reopens/refreshes an expired unprovisioned Setup AP, and clears a crash-loop lockout; hold low for **5 seconds** to erase saved NVS `"wifi_cfg"` credentials, reset power mode to `Auto` (keeping custom hostname), and open the Setup SoftAP. |
| `GPIO 1` | Input (`PULLUP_ENABLE`) | **Preset 1** 12V Trigger | Active-low (`0` = asserted, `U7` Pin 39). External 4.7 kΩ–10 kΩ pull-up to 3.3V recommended for long cable runs. |
| `GPIO 2` | Input (`PULLUP_ENABLE`) | **Preset 2** 12V Trigger | Active-low (`0` = asserted, `U7` Pin 38). |
| `GPIO 42` | Input (`PULLUP_ENABLE`) | **Preset 3** 12V Trigger | Active-low (`0` = asserted, `U7` Pin 35). |
| `GPIO 13` | Input (`PULLUP_ENABLE`) | **USB VBUS Fault (`U9.FAULT`)** | Active-low open-drain `/VBUS_FLT_N` (`TPS2553DBVR` + `10 kΩ` pull-up). Evaluated after `250 ms` blanking + 3-sample debounce; immediately latches `GPIO 21` OFF and latches the `vbus_fault` UI alert until power-off. |
| `GPIO 19` | USB-OTG `D-` | **Hypex USB Data -** | Claims internal USB PHY in Host mode. |
| `GPIO 20` | USB-OTG `D+` | **Hypex USB Data +** | Use the board's `UART0` header (`J2`, `ESP-Prog-2`) for flashing & serial logs. |
| `GPIO 21` | Output (`PULLDOWN_ENABLE`) | **USB VBUS Enable (`U9.EN`)** | Active-high `/VBUS_EN` (`10 kΩ` external pull-down) — sole physical amplifier wake/power output. Driven low immediately on boot with Light-Sleep pad hold, latched OFF on debounced `GPIO 13` fault, and cycled by `usb_driver.c` during USB bus recovery. |

---

## Building, Flashing & Wi-Fi Onboarding (ESP-IDF v5.4+)

This project uses the native **Espressif IoT Development Framework (ESP-IDF v5.4+)** with CMake.

### 1. Build Firmware

Activate your ESP-IDF v5.4+ environment and run `idf.py build`:

```powershell
idf.py build
```

*(Note: `sdkconfig.defaults` targets the `ESP32-S3-WROOM-1-N16R8` with `16 MB` flash, a custom `partitions.csv` (`CONFIG_PARTITION_TABLE_CUSTOM=y`: `2 × 1700 KB` OTA slots at `0x20000` and `0x1d0000`, `256 KB` ELF flash `coredump` partition at `0x379000`, and `nvs` unchanged at `0x9000` / `24 KB` so existing Wi-Fi, hostname, and power settings survive UART reflashing), and `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`. Because `partitions.csv` adds the `coredump` partition after `ota_1`, flash once over UART when migrating from an older partition table.)*

### 2. Flash & Monitor

Connect the ESP32-S3's **UART** port to your computer (on the Rev 3.0 PCB, unplug `5 V` USB-C `J3` and connect `ESP-Prog-2` to `J2`; `LM66200` OR-ing keeps `U9` unpowered during bench flashing) and flash:

```powershell
idf.py -p COMx flash monitor
```

*(Note: `idf.py flash` updates the bootloader, partition table, `otadata`, and `ota_0` while leaving `nvs` at `0x9000` untouched, so saved Wi-Fi, hostname, and power settings are preserved across reflashes. If flashing a smaller 4 MB/8 MB DevKit, adjust `CONFIG_ESPTOOLPY_FLASHSIZE_*` to match its flash chip.)*

### 3. Wireless LAN OTA Updates

Once flashed with the two-slot OTA partition table, you can flash future builds over Wi-Fi without opening the enclosure (requires the amplifier to be **OFF** and the Setup SoftAP to be inactive):

- **Web UI:** Open **`http://amp.local`** (or your custom hostname), tap the **Settings** gear icon, scroll to **Firmware Update** on the **Settings** tab (`/settings`), pick `build/usb_amp_control.bin`, and click **Upload & Flash**. If the amplifier is on, **Turn Amp Off** (`POST /api/power/off`) sets the persisted Power Mode to **Off**: the amplifier stays off after the update until **Auto (12V)** or **Force On** is selected on the Amp Control page (`/`).
- **CLI (`curl`):**
  ```powershell
  curl.exe -X POST --data-binary "@build/usb_amp_control.bin" -H "Content-Type: application/octet-stream" http://amp.local/api/ota/upload
  ```

The ESP32 validates the `ESP32-S3` chip ID and `"usb_amp_control"` app descriptor before erasing flash, writes into the inactive OTA slot (`ota_0` ↔ `ota_1`), verifies the image checksum, reboots, and automatically rolls back to the previous slot if the new firmware fails to start cleanly.

### 4. Connect to Wi-Fi (Mobile Captive Portal)

1. On first boot, connect your phone or laptop to the open **`UsbAmpControl-XXXX`** Wi-Fi network (if 10 idle minutes have elapsed and the AP turned off, tap **`BOOT`** once to reopen it).
2. Your device will automatically open the Wi-Fi Setup captive portal (or browse to **`http://192.168.4.1/setup`**).
3. Select your 2.4 GHz Wi-Fi network, enter the password, and tap **Connect**.
4. Once connected, the portal displays the assigned LAN IP and **`http://amp.local`**, then shuts down the Setup AP after 8 seconds. Open **`http://amp.local`** in any browser on your local network. Wi-Fi configuration endpoints are locked while on LAN; to change Wi-Fi networks later, hold **`BOOT` (`GPIO 0`)** for **5 seconds** to erase saved credentials and reopen the Setup AP.

---

## Operations, Diagnostics & Self-Recovery

### Custom mDNS Hostname

When running multiple controllers on the same LAN, open the **Settings** gear icon (top right of the Web UI), enter a hostname under **Device Name (mDNS)** (`1–32` characters from `a-z`, `0-9`, `-`, not starting or ending with `-`), and click **Save** (or send `POST /api/hostname` with `{"hostname":"sub-left"}`). The name is stored in NVS namespace `"net_cfg"` (separate from `"wifi_cfg"`, so it survives reboots and 5 s `BOOT` Wi-Fi resets) and applied immediately to mDNS. Host/Origin validation also permits ESP-IDF's collision-mangled `B-<digits>.local` variants.

### Crash-Loop Output Lockout

If the controller suffers **3 consecutive abnormal resets** (panic, interrupt/task watchdog, brownout, power glitch, or CPU lockup), `power_control.c` latches `crash_lockout = true` and refuses to energize `GPIO 21` (`VBUS_EN`) so a crash loop cannot repeatedly wake/cycle the amplifier. Clear an active lockout by clicking **Clear** on the Web UI alert banner (or sending WebSocket `clear_crash_lockout`), pressing **`BOOT` (`GPIO 0`)** briefly, or performing any non-crash reset (such as a power cycle or an OTA reboot). Uptime never clears an active lockout; **60 minutes** of clean uptime resets a crash streak that is still below the 3-crash threshold.

### Diagnostics View, `/api/diag` & Flash Core Dumps

- **Web UI:** Tap the **Settings** gear icon -> **Diagnostics** tab (`/settings#diagnostics`) to view Resets, Power, Memory (heap + per-task stack watermarks), Wi-Fi, USB recovery counters, Task Liveness latency, and Flash Core Dump summaries (with a one-click **Copy Backtrace** button). Opening the Diagnostics tab fetches `/api/diag` once on demand (no background polling) and never inhibits Eco Trigger Sleep.
- **HTTP API (`GET /api/diag`):** LAN-only (rejected while Setup AP is active) JSON snapshot of all runtime health counters. Calling `/api/diag` does not reset the Eco Trigger Sleep idle timer.
- **Flash Core Dumps:** Panics, watchdog trips, and liveness aborts write an ELF core dump to the 256 KB `coredump` partition (`0x379000`). Its summary (`task`, `pc`, `backtrace`, `app_sha256`) appears directly in `/api/diag` and the Diagnostics view.
- **Long-Run Polling (`tools/diag_poll.py`):** Stdlib-only host script that polls `/api/diag`, appends JSONL records with UTC timestamps, and alerts on boot count increases, new `heap.min_free` lows, stack watermarks `< 512 B`, crash lockout activation, or reachability changes:
  ```bash
  python3 tools/diag_poll.py http://amp.local --interval 60 --out diag.jsonl --fail-on-reset
  ```
- **Optional Sleep-Residency Profiling (`CONFIG_PM_PROFILING`):** Kept disabled in committed `sdkconfig.defaults` to avoid runtime overhead. To inspect Light Sleep residency via `GET /api/diag?pm=1`, temporarily enable `CONFIG_PM_PROFILING=y` in `menuconfig`, rebuild/flash, query `/api/diag?pm=1`, and revert before committing.

### Task Liveness Supervision

`main/liveness.c` runs a Core 0 task (`liveness`, priority `6`, `3072 B` stack) starting 30 s after boot. It probes `main` (10 s limit), `trigger_monitor` (10 s), `usb_driver` (15 s), `usb_host` (15 s), `wifi_mgr` (60 s), and `httpd` (300 s, safely above the 120 s OTA upload deadline) every **10 s** while the amplifier is ON and every **60 s** while OFF (preserving Tickless Light Sleep). The `httpd` wake-up is sent by the `main` task (via `EVENT_BIT_LIVENESS_HTTPD`, so `liveness` never blocks on lwIP/sockets) and repeated every **60 s** while unanswered. If any supervised task fails to advance its loop counter before its deadline, `liveness` logs the offending task and calls `abort()` so the flash core dump captures the deadlock state.

### Trigger Webhooks

Each of the three 12V trigger inputs (`GPIO 1`, `GPIO 2`, and `GPIO 42`) has two configurable LAN webhooks — **on** (input becomes active) and **off** (input becomes inactive) — for **six hooks** total (`Trigger 1 on` through `Trigger 3 off`), stored in NVS namespace `"hook_cfg"` and configured via the **Settings** gear icon -> **Webhooks** tab (`/settings#webhooks`, or the LAN-only `/api/webhooks` and `/api/webhooks/test` endpoints).

- **Event Source & Request Format:** Hooks follow the independent 3-sample (`3 × 25 ms`) debounced state of each trigger input rather than the priority-encoded active preset. They fire in every power mode (`Auto`, `Force On`, `Force Off`), during crash-loop lockout, and during OTA uploads. At boot, all inputs start inactive so an input already held active fires its on-hook once debounced (boot never fires an off-hook). If multiple inputs change in the same debounce step, off-events are queued first and on-events second, each in ascending trigger order.
  - **Accepted URLs:** `http://<host>[:<port>][<path and query>]`, 1–256 printable ASCII bytes (`0x21`–`0x7E`, no `#`), lowercase `http://` scheme, lowercase host (`a-z`, `0-9`, `.`, `-`), optional port `1`–`65535` (default `80`).
  - **Request:** Plain HTTP/1.1 `GET` over IPv4 without a body, sending `Host: <host>[:<port>]` (`:<port>` only when explicit in the URL), `User-Agent: UsbAmpControl`, and `Connection: close`. Redirects are not followed; only the response status line is read before closing.
- **Example (Shelly Gen2 Smart Switch):**
  - **Trigger 1 on:** `http://<ip>/rpc/Switch.Set?id=0&on=true`
  - **Trigger 1 off:** `http://<ip>/rpc/Switch.Set?id=0&on=false`
- **Delivery & Limits:**
  - Single sender task (`webhook`) with an **8-event FIFO queue** (events arriving while full are dropped and counted in `stats.dropped`).
  - **5 s** total time limit per attempt covering TCP connect, request send, and reading the 12-byte HTTP status prefix (lwIP name resolution runs before the deadline starts).
  - HTTP status **200–299** counts as success. Only attempts that end without an HTTP status (transport/timeout errors) are retried: at most **3 attempts** total with **2 s** and **8 s** waits. Non-2xx HTTP statuses and DNS resolution failures stop after one attempt.
  - **60 s event age limit:** No attempt starts once an event is 60 s old (allows delivery after Eco Trigger Sleep Wi-Fi reconnect while discarding stale events).
  - The Web UI **Test** button queues the same HTTP `GET` request on demand and works even for a disabled hook as long as a URL is saved. Neither hook delivery nor `GET /api/webhooks` inhibits Eco Trigger Sleep.
- **Authentication:** Webhooks carry no credentials; targets requiring HTTP authentication or login return a non-2xx status and fail.
- **Idempotency / Repeats:** If a target's response is lost in transit, the retry mechanism can deliver the same hook more than once. Use explicit on/off endpoints (such as `on=true` / `on=false`) rather than toggle endpoints.
- **Visibility:** Configured URLs (including any query tokens) are never written to serial logs or `/api/diag`, but any client on the LAN can read them via `GET /api/webhooks` or the **Webhooks** view (rejected while the Setup AP is active).

---

## Architecture Overview

| Module | Core Affinity | Responsibility |
| :--- | :--- | :--- |
| `main/main.c` | Core 0 | Early GPIO safety init, `GPIO 26` PSRAM `SPICS1` Light-Sleep pull-up, deterministic subsystem init/start barrier, OTA rollback confirmation (`esp_ota_mark_app_valid_cancel_rollback()`), and FreeRTOS task-notification state broadcast coalescer. |
| `main/power_control.c` | Core 0 | `GPIO 1/2/42` glitch-filtered & debounced trigger polling, `GPIO 21` USB VBUS wake/power switch control + latched fault shutoff on `GPIO 13`, bounded `7 s` `POWERING_ON` standby wait before `OUT 0x08 0x00` + USB detach settle, NVS-persisted `AUTO`/`FORCE_ON`/`FORCE_OFF` + Eco Sleep state machine, `3 s` USB settle cooldown, 3-crash output lockout, and Task Watchdog supervision. |
| `main/usb_driver.c` | Core 1 | Power-gated `usb_host_lib_task` + `usb_driver_task` (`root_port_unpowered` + `USB_WRAP` PHY/clock gating in standby), hot-plug enumeration & endpoint/root-port recovery (including physical `GPIO 21` VBUS power-cycling and recovery telemetry counters), in-flight guarded 64-byte interrupt transfers, and Hypex HID state codec. |
| `main/wifi_manager.c` | Core 0 | NVS `"wifi_cfg"` credential persistence & `"net_cfg"` hostname persistence, all-channel RSSI-sorted STA roaming, event-independent STA recovery & 10 min no-IP restart, SoftAP `UsbAmpControl-XXXX` (with 10 min idle shutoff when unprovisioned) + UDP `:53` Captive DNS onboarding, `GPIO 0` short-press/5 s hold handling, 3-tier dynamic Wi-Fi power-save (`MAX_MODEM`/`MIN_MODEM`/`NONE`) + Eco Sleep radio suspend, and mDNS (`<hostname>.local` + `_http._tcp`). |
| `main/diag.c` | Core 0 | NVS `"diag"` per-boot reset-reason counter blob and `/api/diag` JSON diagnostics builder (heap, task stacks, Wi-Fi/USB/power/liveness stats, ELF core dump summary, optional `pm` dump). |
| `main/liveness.c` | Core 0 | Priority-6 event-driven task liveness supervisor probing all 6 core tasks without blocking Tickless Light Sleep and aborting on deadlock. |
| `main/webhook.c` (`webhook_http.c`, `webhook_client.c`) | Core 0 | NVS `"hook_cfg"` persistence for 6 per-trigger on/off LAN HTTP `GET` webhooks, lock-free 8-event FIFO queue drained by the `webhook` sender task (5 s attempt deadline, 3 attempts on transport errors, 60 s event age limit, no URL logging), and on-demand test delivery. |
| `main/blind_test.c` | Core 0 | Server-side Blind A/B & ABX test engine, preset identity masking, pop-free muted switching, and binomial *p*-value calculation. |
| `main/web_server.c` | Core 0 | Embedded control SPA & unified `/settings` (`/setup`) HTTP/REST handlers (build-time gzipped `index.html`, `index.css`, `index.js`, `settings.html`, `favicon.ico` with `Content-Encoding: gzip`, `Vary: Accept-Encoding`, and ETag revalidation), LAN-only `/ws`, `/api/ota/*`, `/api/power/off`, `/api/diag`, `/api/hostname`, & `/api/webhooks{,/test}` endpoints with `Origin`/`Host` validation, `httpd_queue_work` async broadcasts, and JSON RPC dispatch. |

---

## USB HID Protocol Summary

Communication with the Hypex `DSP3-213` USB interface (`VID 0x345E`, `PID 0x03E8`, USB 2.0 Full-Speed HID, Self-Powered, `bMaxPower = 100 mA` — shared across 1-way and multi-way FusionAmps) uses 64-byte interrupt transfers over **OUT `0x01`** (commands, `1 ms` interval) and **IN `0x81`** (responses, `1 ms` interval):

- **Device Capabilities & Extended Info Queries (`0x06 0x01 ...` -> `IN 0x06`, `0x06 0x03 ...` -> `IN 0x66`):**
  - Read-only startup queries returning `DSP3-213` product ID (`IN 0x06` `Byte 1`: `0x10..0x1A` = `"DSP3-213 (FusionAmp)"`), exact amplifier `Productcode` (`IN 0x66` `Byte 11 & 0x1F`: `2..9` = `"FA122"`, `"FA123"`, `"FA251"`, `"FA252"`, `"FA253"`, `"FA501"`, `"FA502"`, `"FA503"`), DSP firmware `major.minor` (`IN 0x06` `Bytes 2–3`, e.g., `5.6`; `Byte 4` is the low 8 bits of the cold-boot peripheral presence/status bitmask), amplifier channel count (`Byte 5`: `1` on `FA251`/`FA501`, `2` on `FAx2`, `3` on `FAx3`), analog input count (`Byte 13`: `3` = `XLR/RCA/High-Level` on 1-way models, `2` = `XLR/RCA` on 2/3-way models), capability flags (`Byte 14`: `bit 0` = digital input support, `bit 7` = FIR filter support when `fw >= 5.1`), and HFD bundle `FW Version` (`Bytes 15–18` as two `uint16_t` LE integers, e.g., `5.83`).
- **Settings Write / Status Report (`0x05`):**
  - Outgoing write commands copy `DSP3-213` settings in `Bytes 0–36` of the latest `0x05` status report (preserving display dim, timeout, startup volume, subwoofer flags, and FIR configuration), apply HFD-matched field bitmasks (`Bytes 6, 11, 27, 31, 36`), explicitly zero `Byte 1` (non-zero aborts writes in firmware), `Byte 23` (4-bit EEPROM-commit mask for `Bytes 24–27` and `35–36` — kept `0x00` to avoid EEPROM wear), and unused/scratch indices `5, 26, 32, 33, 34`, and zero `Bytes 37–63`.
  - `Byte 0`: `0x05` report ID.
  - `Byte 1`: Active preset source echo (`bits 0..3`) in `IN` responses; must be `0x00` in `OUT` writes (non-zero skips applying settings and only returns `IN 0x05`).
  - `Byte 2`: Active preset (`1`, `2`, or `3`). Official HFD and `UsbAmpControl` both preserve `Bytes 3–4` playback volume across preset switches.
  - `Bytes 3–4`: Signed little-endian `int16_t` target volume in `0.01 dB` units (`-9600` = `-96.00 dB`, `1800` = `+18.00 dB`).
  - `Byte 6`: Bit 7 (`0x80`) = Mute flag (`1` = Muted, `0` = Unmuted; explicitly cleared on volume writes so `DSP3-213` updates its `0x800004DA` mute mirror and forwards unmute to any Slave amplifier); bits `0..2` = system flags.
  - `Bytes 12–14`: Per-preset configuration for Presets 1–3 (`bits 0..3` = `input_source_t`: `0=SCAN`, `1=XLR`, `2=RCA`, `3=HIGH_LEVEL` [1-way], `4=SPDIF`, `5=AES`, `6=OPT`, `7=EXT`; `bit 4` (`0x10`) = EQ enabled, forwarded to linked Slave amplifiers via Master→Slave UART; upper bits `0xE0` such as `0x80` on 1-way subwoofer profiles are preserved across writes).
  - `Bytes 15–20`: Per-preset relative gain offsets for Presets 1–3 (`int16_t` LE `0.01 dB`, preserved across writes and checked for level-matching warnings in Blind A/B & ABX setup).
  - `Byte 23`: 4-bit EEPROM-commit mask (`bit 0` → `Bytes 24–25`, `bit 1` → `Byte 26`, `bit 2` → `Byte 27`, `bit 3` → `Bytes 35–36`); always cleared to `0x00` on `OUT 0x05` writes to prevent EEPROM wear.
  - `Bytes 28–30` & `Byte 31`: Per-preset FIR filter status and bypass control for Presets 1–3 (affects the USB-connected speaker only; the Master→Slave UART link has no FIR command). `Byte 31` `bits 0..2` select FIR placement per preset (`0` = Global Input FIR, where `Byte 28+idx` `bit 7` [`0x80`] indicates loaded and `bit 3` [`0x08`] enables/bypasses; `1` = Per-Channel Output FIR, where `bits 4..6` [`0x70`] indicate loaded on `Ch1..Ch3` and `bits 0..2` [`0x07`] enable/bypass `Ch1..Ch3`).
  - `Bytes 35–36`: Display dim / system configuration preserved across `OUT 0x05` writes (e.g., `0x31 0x01` on `FA253`, `0xF6 0x01` on `FA251`, with `Byte 36` bit 2 cleared on `OUT` matching HFD; only written to EEPROM when `Byte 23` bit 3 is set).
  - `Bytes 44–45` *(status response)*: Locked digital input sample rate in `0.1 kHz` (`uint16_t` LE, e.g., `441` = `44.1 kHz`, `0` when analog/unlocked).
  - `Byte 50` *(status response)*: Currently locked/auto-detected `input_source_t`.
  - `Bytes 52–53` *(status response)*: Effective post-offset/post-clamp DSP gain (`int16_t` LE `0.01 dB`).
  - `Bytes 55–56` *(status response)*: Amplifier module & SMPS temperatures (`int8_t` `°C`).
  - `Bytes 57–58` *(status response)*: Hardware thermal/protection fault flags (`Byte 57`) and audio clip / `-6 dB` thermal dim flags (`Byte 58`).
- **Status Poll Request (`0x06 0x02 ...`):** Requests a 64-byte `0x05` status report.
- **DSP Standby Command (`0x08 0x00 ...` -> `IN 0x08`):** Puts the USB-connected Master and any linked Slave amplifiers into standby before `UsbAmpControl` disables USB VBUS (`GPIO 21`). Subcommands `0x08 0x14` / `0x08 0x15` (and `0x40`) commit EEPROM/flash and are never sent.
- **Filter Name Request (`0x03 0x08 ...`):** Returns `0x03 0x00 <ASCII>` (`Byte 1 != 0` reads 32 bytes from flash into `Bytes 2–33`; `UsbAmpControl` and HFD parse up to 30 characters in `Bytes 2–31`, terminated by `0x00` or unprogrammed-flash `0xFF`, queried on connect and refreshed on preset switches).
