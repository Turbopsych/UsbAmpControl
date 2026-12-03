# ESP32-S3 Hypex Fusion Amplifier Controller (`UsbAmpControl`)

`UsbAmpControl` turns an **ESP32-S3** into a networked USB-OTG Host controller, 12V trigger supervisor, and blind listening test platform for **Hypex Fusion** series DSP plate amplifiers (e.g., FA122, FA123, FA251, FA252, FA253, FA501, FA502, FA503).

It replaces or complements the standard Hypex IR remote by speaking the native 64-byte USB HID protocol used by **Hypex Filter Designer (HFD)**, exposing a fast single-page WebSocket UI at **`http://amp.local`** with zero-code **Mobile Captive-Portal Wi-Fi Onboarding**.

## Disclaimer

**Use at your own risk.** The USB HID protocol was hardware-verified against Hypex Filter Designer on both a **Hypex FA253** (3-way) and a **Hypex FA251** (1-way subwoofer) plate amplifier. Behavior may vary across other hardware or firmware revisions.

---

## Features

- **Mobile Captive-Portal Wi-Fi Onboarding (NVS-Backed):**
  - No hardcoded Wi-Fi credentials or recompilation required: on first boot (when unprovisioned), the controller opens a **`UsbAmpControl-XXXX`** Setup AP (`http://192.168.4.1/setup`) with automatic iOS/Android captive-portal pop-up, live network scan, NVS credential storage, and automatic handoff to **`http://amp.local`**.
  - Once provisioned, routine router reboots and power outages stay in low-power STA mode with silent `1–30 s` backoff (never exposing an unencrypted SoftAP); switch networks anytime from `/setup` or hold the board's **`BOOT` (`GPIO 0`)** button for **5 seconds** to erase saved Wi-Fi credentials and reopen the Setup AP.
- **Real-Time WebSocket Control (`http://amp.local`):**
  - Responsive single-page web UI embedded directly into flash (`EMBED_TXTFILES` / `EMBED_FILES`) with automatic mDNS discovery (`amp.local`, `_http._tcp` port 80) and `Origin`/`Host` WebSocket handshake protection.
  - Multi-client real-time state synchronization across phones, tablets, and desktop browsers.
- **Full Amplifier DSP Control:**
  - **Presets (`1`–`3`):** Switch presets cleanly while preserving the current playback volume.
  - **Precision Volume (`-96.0 dB` to `+18.0 dB`):** Hardware-exact `DSP3-213` range with end-to-end `0.01 dB` (`int16_t` centi-dB) protocol resolution, `0.5 dB` fine step buttons, throttled live slider updates, Master+Slave mute-mirror synchronization on volume writes, and a default **`0.0 dB` safety soft-cap** with an explicit boost unlock toggle for `+0.0 dB` to `+18.0 dB`.
  - **Mute, HFD Device Info & Live Health Telemetry:** Instant mute toggle and live top-of-page **Device info** readout matching Hypex Filter Design (`Name`: `DSP3-213 (FusionAmp)`, `Productcode`: `FA122`–`FA503`, `FW Version`: bundle e.g. `5.83`, active `DSP filename`, amplifier & SMPS `Temperatures`, and `DSP status` with digital sample-rate lock, clipping, thermal `-6 dB` dim, and protection fault indicators).
  - **Per-Preset Input Source, EQ & FIR:** Automatic model capability detection (`0x06 0x01`) dynamically exposes valid input sources per connected amplifier (`SCAN`, `XLR`, `RCA`, `HIGH-LEVEL` on 1-way subwoofer models like `FA251`/`FA501`; `SCAN`, `XLR`, `RCA`, `SPDIF`, `AES`, `OPT`, `EXT` on 2/3-way models like `FA253` — including live readout of the auto-detected source in `SCAN` mode), independent DSP EQ toggles, and per-preset **FIR** status/bypass buttons supporting both global Input FIR and per-channel Output FIR (`FIR k/N` when partially enabled, automatically disabled when no FIR filter is uploaded to a preset or when DSP firmware lacks FIR support).
- **Unified Mains Power & 12V Trigger State Machine:**
  - **Three Operating Modes:** `Auto (12V Trigger)`, `Force On`, and `Force Off` selectable directly from the Web UI with live relay, USB readiness, 10 s shutdown countdown, and 45 s cooldown telemetry.
  - **Hardware Protection:** Glitch-free early boot initialization and Light-Sleep pad hold on `GPIO 14` & `GPIO 21`, **10 s trigger-loss shutdown delay**, and **45 s SMPS NTC inrush cooldown** persisted in `RTC_NOINIT_ATTR` across warm/watchdog resets.
  - **Noise-Immune Trigger Inputs & 24/7 Low-Power Sleep:** Active-low optocoupler inputs (`GPIO 1/2/42`) combine internal pull-ups, ESP32-S3 hardware pin glitch filters, multi-sample software debouncing, and `< 1 ms` polarity-aware Light Sleep wakeup across both RTC (`GPIO 1/2`) and digital (`GPIO 42`) trigger pins:
    - **Connected Standby (`~2.5–3.2 mA` MCU, Default):** FreeRTOS Tickless Automatic Light Sleep + relay-gated USB-OTG Host (`USB_WRAP` FSLS analog PHY pads & peripheral clock powered down while `GPIO 14` is low) + dynamic `WIFI_PS_MAX_MODEM` (`listen_interval = 3`) cuts idle MCU power by `~97%` while keeping **`http://amp.local`** ("Force On") reachable 24/7; automatically boosts back to `240 MHz` + `WIFI_PS_NONE` and powers on USB-OTG whenever the amplifier relay energizes.
    - **Eco Trigger Sleep (`~0.24 mA` MCU, Web UI Toggle):** Optional NVS-persisted toggle (`"power_cfg"`) that suspends Wi-Fi after `60 s` in `Auto` standby (`-99.8%` MCU power) and wakes immediately on any `12V` trigger (`GPIO 1/2/42`) or a tap of the `BOOT` (`GPIO 0`) button.
- **ESP32-Managed Blind Listening Tests (A/B & ABX):**
  - **Blind A/B Preference Test:** Timed randomized switching between two presets with server-side like tallying and per-preset listening exposure tracking.
  - **Blind ABX Identification Test:** Server-managed trials (`A`, `B`, and hidden `X`) with exact binomial cumulative *p*-value calculation.
  - **Strict Identity Masking & Pop-Free Switching:** While a blind test is running, the ESP32 redacts `preset`, `filter_name`, `eq_on`, `fir_on`/`fir_loaded`/`fir_mode`/`fir_loaded_mask`/`fir_enabled_mask`, and `preset_source` from all WebSocket broadcasts, locks out 12V trigger preset overrides, and executes atomic `mute -> switch -> unmute` transitions (even on same-preset random repeats) to mask FIR/IIR reload cues.

---

## Hardware Requirements & Pinout

1. **ESP32-S3 Development Board** with dual USB ports or external USB-OTG breakout (e.g., `ESP32-S3-DevKitC-1`).
2. **Hypex Fusion Plate Amplifier** connected via USB to the ESP32-S3 USB-OTG Host port.
3. **(Optional) 3.3V-Compatible Mains Relay Module** switching AC mains to the amplifier(s).
4. **(Optional) 12V Optocoupler Trigger Interface** (e.g., PC817 / LTV-817 open-collector channels) converting 12V preamp/AVR trigger outputs to active-low 3.3V logic.
5. **5V Power Supply** continuously powering the ESP32-S3 (or the integrated `IRM-03-5` `5 V` AC/DC PSU + `TLV62569` buck on the Rev 2.3 custom PCB in `hardware/usb_amp_control_pcb/BOM.md`).
6. **Non-Conductive Enclosure** (plastic / 3D-printed, e.g. ABS/PC UL94 V-0) — keeps the ESP32-S3 onboard PCB Wi-Fi antenna unobstructed, avoids 12V trigger-to-`PE` ground loops on the `3.5 mm` jacks, and requires no chassis earthing.

### Required Hypex Amplifier Setting

> [!IMPORTANT]
> In **Hypex Filter Design (HFD)**, turn **Auto signal detect / Low-power standby OFF** on every amplifier controlled by `UsbAmpControl`. The controller's mains relay and 12V triggers already handle power on/off.
>
> With auto sensing enabled, Hypex `DSP3-213` firmware (verified on v5.83) can cold-start with the OLED front panel dark or frozen on the Hypex logo. Preset and volume changes then don't show up until you press `OK` on the IR remote, and the display stays like that until the amplifier is rebooted. This also happens without `UsbAmpControl` connected, and `UsbAmpControl` doesn't try to work around it.

### GPIO Assignments

| ESP32-S3 Pin | Direction / Mode | Function | Notes |
| :--- | :--- | :--- | :--- |
| `GPIO 0` | Input (`PULLUP_ENABLE`) | **Wi-Fi Reset / Wake (`BOOT`)** | Short press wakes Wi-Fi from Eco Trigger Sleep for 60 s; hold low for **5 seconds** to erase saved NVS Wi-Fi credentials and open the Setup SoftAP. |
| `GPIO 1` | Input (`PULLUP_ENABLE`) | **Preset 1** 12V Trigger | Active-low (`0` = asserted, `U7` Pin 39). External 4.7 kΩ–10 kΩ pull-up to 3.3V recommended for long cable runs. |
| `GPIO 2` | Input (`PULLUP_ENABLE`) | **Preset 2** 12V Trigger | Active-low (`0` = asserted, `U7` Pin 38). |
| `GPIO 42` | Input (`PULLUP_ENABLE`) | **Preset 3** 12V Trigger | Active-low (`0` = asserted, `U7` Pin 35). |
| `GPIO 13` | Input (`PULLUP_ENABLE`) | **USB VBUS Fault (`U9.FAULT`)** | Rev 2.2/2.3 active-low open-drain `/VBUS_FLT_N` (`TPS2553DBVR` + `10 kΩ` pull-up); internal pull-up keeps Rev 2.0/2.1 boards compatible. Evaluated after `250 ms` blanking + 3-sample debounce; immediately latches `GPIO 21` OFF on Rev 2.3 (and latches the `vbus_fault` UI alert until relay off on Rev 2.2/2.3) without cutting `GPIO 14`. |
| `GPIO 14` | Output (`PULLDOWN_ENABLE`) | **Mains Power Relay** | Active-high (`1` = Relay ON, `0` = Relay OFF). Driven low immediately on boot with Light-Sleep pad hold. |
| `GPIO 19` | USB-OTG `D-` | **Hypex USB Data -** | Claims internal USB PHY in Host mode. |
| `GPIO 20` | USB-OTG `D+` | **Hypex USB Data +** | Use the board's `UART0` USB-bridge port (`J2`) for flashing & serial logs. |
| `GPIO 21` | Output (`PULLDOWN_ENABLE`) | **USB VBUS Enable (`U9.EN`)** | Rev 2.3 active-high `/VBUS_EN` (`10 kΩ` external pull-down); staggered `50 ms` after `GPIO 14`, latched OFF on debounced `GPIO 13` fault, and cycled by `usb_driver.c` during USB bus recovery without cutting `230 V AC` (harmless no-op on Rev 2.0–2.2). |

---

## Building, Flashing & Wi-Fi Onboarding (ESP-IDF v5.4+)

This project uses the native **Espressif IoT Development Framework (ESP-IDF v5.4+)** with CMake.

### 1. Build Firmware

Activate your ESP-IDF v5.4+ environment and run `idf.py build`:

```powershell
idf.py build
```

*(Note: `sdkconfig.defaults` targets the Rev 2.2/2.3 `ESP32-S3-WROOM-1-N16R8` with `16 MB` flash, `CONFIG_PARTITION_TABLE_TWO_OTA_LARGE=y` (`2 × 1700 KB` OTA slots, `nvs` unchanged at `0x9000` / `0x6000` so existing Wi-Fi/Eco settings survive UART reflashing), and `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`. For smaller 2 MB DevKits, switch back to `CONFIG_ESPTOOLPY_FLASHSIZE_2MB=y` + `CONFIG_PARTITION_TABLE_SINGLE_APP_LARGE=y`.)*

### 2. Flash & Monitor

Connect the ESP32-S3's **UART** port to your computer (on the Rev 2.2/2.3 PCB, **unplug `230 V AC` first** and connect `ESP-Prog-2` to `J2`) and flash:

```powershell
idf.py -p COMx flash monitor
```

*(Note: `idf.py flash` updates the bootloader, partition table, `otadata`, and `ota_0` while leaving `nvs` at `0x9000` untouched, so saved Wi-Fi and Eco Sleep settings are preserved across reflashes. If flashing a smaller 4 MB/8 MB DevKit, set `CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y` / `8MB` to match its flash chip.)*

### 3. Wireless LAN OTA Updates

Once flashed with the two-slot OTA partition table, you can flash future builds over Wi-Fi without opening the enclosure (requires the amplifier relay to be **OFF**):

- **Web UI:** Open **`http://amp.local`**, tap **Firmware Update** in the footer, pick `build/usb_amp_control.bin`, and click **Upload & Flash**.
- **CLI (`curl`):**
  ```powershell
  curl.exe -X POST --data-binary "@build/usb_amp_control.bin" -H "Content-Type: application/octet-stream" http://amp.local/api/ota/upload
  ```

The ESP32 validates the `ESP32-S3` chip ID and `"usb_amp_control"` app descriptor before erasing flash, writes into the inactive OTA slot (`ota_0` ↔ `ota_1`), verifies the image checksum, reboots, and automatically rolls back to the previous slot if the new firmware fails to start cleanly.

### 4. Connect to Wi-Fi (Mobile Captive Portal)

1. On first boot, connect your phone or laptop to the open **`UsbAmpControl-XXXX`** Wi-Fi network.
2. Your device will automatically open the Wi-Fi Setup captive portal (or browse to **`http://192.168.4.1/setup`**).
3. Select your 2.4 GHz Wi-Fi network, enter the password, and tap **Connect**.
4. Once connected, the portal displays the assigned LAN IP and **`http://amp.local`**, then shuts down the Setup AP after 8 seconds. Open **`http://amp.local`** in any browser on your local network (use **Wi-Fi Setup** at `/setup` or hold **`BOOT`** for 5 s to reconfigure later).

---

## Architecture Overview

| Module | Core Affinity | Responsibility |
| :--- | :--- | :--- |
| `main/main.c` | Core 0 | Early GPIO safety init, deterministic subsystem init/start barrier, OTA rollback confirmation (`esp_ota_mark_app_valid_cancel_rollback()`), and FreeRTOS task-notification state broadcast coalescer. |
| `main/power_control.c` | Core 0 | `GPIO 1/2/42` glitch-filtered & debounced trigger polling, `GPIO 14` relay control, `GPIO 21` staggered USB VBUS switch control + latched fault shutoff on `GPIO 13` (`250 ms` blanking + 3-sample debounce), `AUTO`/`FORCE_ON`/`FORCE_OFF` state machine, `RTC_NOINIT_ATTR` warm-reset `45 s` cooldown protection, and Task Watchdog supervision. |
| `main/usb_driver.c` | Core 1 | Relay-gated `usb_host_lib_task` + `usb_driver_task` (`root_port_unpowered` + `USB_WRAP` PHY/clock gating in standby), hot-plug enumeration & endpoint/root-port recovery (including Rev 2.3 physical `GPIO 21` VBUS power-cycling), in-flight guarded 64-byte interrupt transfers, and Hypex HID state codec. |
| `main/wifi_manager.c` | Core 0 | NVS `"wifi_cfg"` credential persistence, SoftAP `UsbAmpControl-XXXX` + UDP `:53` Captive DNS onboarding, `GPIO 0` 5 s reset hold, dynamic `WIFI_PS_MAX_MODEM`/`WIFI_PS_NONE` STA mode + Eco Sleep radio suspend, and mDNS (`amp.local` + `_http._tcp`). |
| `main/blind_test.c` | Core 0 | Server-side Blind A/B & ABX test engine, preset identity masking, pop-free muted switching, and binomial *p*-value calculation. |
| `main/web_server.c` | Core 0 | Embedded SPA & `/setup` onboarding HTTP/REST handlers (`index.html`, `index.css`, `index.js`, `onboarding.html`, `favicon.ico`), `/ws` `Origin`/`Host` validation, `httpd_queue_work` async broadcasts, and JSON RPC dispatch. |

---

## USB HID Protocol Summary

Communication with the Hypex `DSP3-213` USB interface (`VID 0x345E`, `PID 0x03E8`, USB 2.0 Full-Speed HID, Self-Powered, `bMaxPower = 100 mA` — shared across 1-way and multi-way FusionAmps) uses 64-byte interrupt transfers over **OUT `0x01`** (commands, `1 ms` interval) and **IN `0x81`** (responses, `1 ms` interval):

- **Device Capabilities & Extended Info Queries (`0x06 0x01 ...` -> `IN 0x06`, `0x06 0x03 ...` -> `IN 0x66`):**
  - Read-only startup queries returning `DSP3-213` product ID (`IN 0x06` `Byte 1`: `0x10..0x1A` = `"DSP3-213 (FusionAmp)"`), exact amplifier `Productcode` (`IN 0x66` `Byte 11 & 0x1F`: `2..9` = `"FA122"`, `"FA123"`, `"FA251"`, `"FA252"`, `"FA253"`, `"FA501"`, `"FA502"`, `"FA503"`), DSP firmware `major.minor` & build (`IN 0x06` `Bytes 2–4`, e.g., `5.6` build `50`), amplifier channel count (`Byte 5`: `1` on `FA251`/`FA501`, `2` on `FAx2`, `3` on `FAx3`), analog input count (`Byte 13`: `3` = `XLR/RCA/High-Level` on 1-way models, `2` = `XLR/RCA` on 2/3-way models), capability flags (`Byte 14`: `bit 0` = digital input support, `bit 7` = FIR filter support when `fw >= 5.1`), and HFD bundle `FW Version` (`Bytes 15–18` as two `uint16_t` LE integers, e.g., `5.83`).
- **Settings Write / Status Report (`0x05`):**
  - Outgoing write commands copy `DSP3-213` settings in `Bytes 0–36` of the latest `0x05` status report (preserving display dim, timeout, startup volume, subwoofer flags, and FIR configuration), apply `DSP3-213` field bitmasks (`Bytes 6, 11, 27, 31, 36`), explicitly zero read-only/scratch indices `1, 5, 23, 26, 32, 33, 34`, and zero `Bytes 37–63`.
  - `Byte 0`: `0x05` report ID.
  - `Byte 1`: Active preset source echo in `IN` responses; must be `0x00` in `OUT` writes.
  - `Byte 2`: Active preset (`1`, `2`, or `3`). Official HFD and `UsbAmpControl` both preserve `Bytes 3–4` playback volume across preset switches.
  - `Bytes 3–4`: Signed little-endian `int16_t` target volume in `0.01 dB` units (`-9600` = `-96.00 dB`, `1800` = `+18.00 dB`).
  - `Byte 6`: Bit 7 (`0x80`) = Mute flag (`1` = Muted, `0` = Unmuted; explicitly cleared on volume writes so `DSP3-213` updates its `0x800004DA` mute mirror and forwards unmute to any Slave amplifier); bits `0..2` = system flags.
  - `Bytes 12–14`: Per-preset configuration for Presets 1–3 (`bits 0..3` = `input_source_t`: `0=SCAN`, `1=XLR`, `2=RCA`, `3=HIGH_LEVEL` [1-way], `4=SPDIF`, `5=AES`, `6=OPT`, `7=EXT`; `bit 4` (`0x10`) = EQ enabled; upper bits `0xE0` such as `0x80` on 1-way subwoofer profiles are preserved across writes).
  - `Bytes 15–20`: Per-preset relative gain offsets for Presets 1–3 (`int16_t` LE `0.01 dB`, preserved across writes and checked for level-matching warnings in Blind A/B & ABX setup).
  - `Bytes 28–30` & `Byte 31`: Per-preset FIR filter status and bypass control for Presets 1–3. `Byte 31` `bits 0..2` select FIR placement per preset (`0` = Global Input FIR, where `Byte 28+idx` `bit 7` [`0x80`] indicates loaded and `bit 3` [`0x08`] enables/bypasses; `1` = Per-Channel Output FIR, where `bits 4..6` [`0x70`] indicate loaded on `Ch1..Ch3` and `bits 0..2` [`0x07`] enable/bypass `Ch1..Ch3`).
  - `Bytes 35–36`: Display dim / system configuration preserved across `OUT 0x05` writes (e.g., `0x31 0x01` on `FA253`, `0xF6 0x01` on `FA251`, with `Byte 36` bit 2 cleared on `OUT`).
  - `Bytes 44–45` *(status response)*: Locked digital input sample rate in `0.1 kHz` (`uint16_t` LE, e.g., `441` = `44.1 kHz`, `0` when analog/unlocked).
  - `Byte 50` *(status response)*: Currently locked/auto-detected `input_source_t`.
  - `Bytes 52–53` *(status response)*: Effective post-offset/post-clamp DSP gain (`int16_t` LE `0.01 dB`).
  - `Bytes 55–56` *(status response)*: Amplifier module & SMPS temperatures (`int8_t` `°C`).
  - `Bytes 57–58` *(status response)*: Hardware thermal/protection fault flags (`Byte 57`) and audio clip / `-6 dB` thermal dim flags (`Byte 58`).
- **Status Poll Request (`0x06 0x02 ...`):** Requests a 64-byte `0x05` status report.
- **Filter Name Request (`0x03 0x08 ...`):** Returns `0x03 0x00 <ASCII>` containing up to 30 characters (`Bytes 2–31`, terminated by `0x00` or unprogrammed-flash `0xFF`) of the active DSP filter name (queried on connect and refreshed on preset switches).
