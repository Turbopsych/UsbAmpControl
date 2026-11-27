# Project Rules – UsbAmpControl (ESP32-S3 Hypex Fusion Controller)

## Language & Communication
- **No specific conversation language is required:** Always reply in the language used by the user in the current conversation (concise, direct, and technically precise).

## Hardware & Architecture
- **Target Hardware:** ESP32-S3 (`CONFIG_IDF_TARGET="esp32s3"`) with USB-OTG Host (`GPIO 19` D- / `GPIO 20` D+) connected to a **Hypex Fusion** series DSP amplifier (e.g., FA253 3-way, FA251 1-way subwoofer).
- **Power & GPIO Control (`main/power_control.c` / `main/power_control.h`, `main/wifi_manager.c`):**
  - Active-low 12V optocoupler trigger inputs (`GPIO_PULLUP_ENABLE` + hardware pin glitch filters + software debounce + `< 1 ms` polarity-aware Light Sleep GPIO wakeup): `GPIO 1` (Preset 1), `GPIO 2` (Preset 2), `GPIO 42` (Preset 3).
  - Amplifier mains power relay output: `GPIO 14` (active-high, early safe-low boot init + `gpio_hold_en` / `gpio_sleep_sel_dis` across Light Sleep, unified `AUTO` / `FORCE_ON` / `FORCE_OFF` state machine, 10 s power-off delay, and 10 s SMPS NTC power-off cooldown persisted in `RTC_NOINIT_ATTR` across warm resets).
  - 24/7 Standby Power Management: FreeRTOS Tickless Automatic Light Sleep (`240 MHz` <-> `40 MHz` DFS, `CONFIG_PM_POWER_DOWN_CPU_IN_LIGHT_SLEEP=y`, digital IO wake preserved for `GPIO 42`), relay-gated USB-OTG Host (`root_port_unpowered` + `USB_WRAP` FSLS analog PHY pad & peripheral clock gating when `GPIO 14` is low), dynamic `WIFI_PS_MAX_MODEM` Connected Standby (`http://amp.local` reachable 24/7), and optional NVS-backed **Eco Trigger Sleep** (`"power_cfg"`, stops Wi-Fi after 60 s in `AUTO` off and wakes on `GPIO 1/2/42` or `GPIO 0`).
  - Physical Wi-Fi credential reset & wake input: `GPIO 0` (`BOOT` button, active-low interrupt + Light Sleep wake; short press wakes Wi-Fi from Eco Sleep for 60 s, hold 5 s to clear NVS `"wifi_cfg"` credentials and activate Setup SoftAP).
- **USB HID Protocol (`main/usb_driver.c` / `main/usb_driver.h`):**
  - Hardware-verified 64-byte interrupt transfers against Hypex `DSP3-213` (`VID 0x345E` / `PID 0x03E8`, `OUT 0x01` commands, `IN 0x81` status responses) on both **FA253** and **FA251**: read-only `0x06 0x01` capability detection (`IN 0x06` channel count & valid input source bitmask), `0x05` settings writes copying `Bytes 0..43` (preserving display/dim config at `Bytes 35..36` and per-preset upper flags at `Bytes 12..14`, zeroing read-only/scratch indices `1, 5, 23, 26, 32..34` and telemetry tail `44..63`), controlling presets (`1`–`3`, preserving current volume across switches), volume (`-99.0` to `+18.0 dB` as little-endian `int16_t` centi-dB `dB × 100`), mute (`Byte 6` bit 7), model-aware input sources (`SCAN`, `XLR`, `RCA`, `HIGH_LEVEL` on 1-way models; `SCAN`, `XLR`, `RCA`, `SPDIF`, `AES`, `OPT`, `EXT` on 2/3-way models), per-preset EQ flags, and active DSP filter names (`0x03 0x08`, refreshed on preset switches).
- **Networking, Onboarding, Blind Testing & Web UI (`main/wifi_manager.c`, `main/blind_test.c`, `main/web_server.c`):**
  - NVS-backed Wi-Fi STA (`"wifi_cfg"` namespace, `WIFI_PS_NONE` low-latency mode) with automatic SoftAP (`UsbAmpControl-XXXX`, `192.168.4.1`) + UDP `:53` Captive DNS onboarding portal (`/setup`, `main/onboarding.html`), NVS erase-retry recovery, and mDNS responder (`http://amp.local`, `_http._tcp` port 80).
  - Embedded web UI (`main/index.html`, `main/index.css`, `main/index.js`, `main/onboarding.html`, `main/favicon.ico` via `EMBED_TXTFILES` / `EMBED_FILES`), `/ws` & `/api/wifi/*` `Origin`/`Host` validation, real-time WebSocket state sync marshaled via `httpd_queue_work`, and server-managed Blind A/B & ABX preset comparison modes with identity masking.
- **FreeRTOS Task Layout:** USB Host library (`usb_host`) & class driver (`driver`) tasks run pinned to **Core 1**; `app_main` state dispatcher, `trigger_monitor`, `blind_test`, `wifi_mgr` / `captive_dns`, Wi-Fi/mDNS, and `esp_http_server` (`httpd`) tasks run pinned to **Core 0** (`CONFIG_FREERTOS_HZ=1000`).

## Build & Verification (Windows / ESP-IDF)
- Activate the local ESP-IDF environment (`C:\Espressif\tools\Microsoft.v5.4.4.PowerShell_profile.ps1`) and build directly in `C:\dev\UsbAmpControl` using `idf.py build` (see `.agents/skills/espidf-workflow/SKILL.md`). Keep intentional Kconfig settings synchronized in `sdkconfig.defaults`.
- Wi-Fi credentials are provisioned at runtime in NVS via the `/setup` captive portal (no `secrets.h` required at build time).
- Always run `idf.py build` and verify zero build errors after modifying C code, CMake files, or embedded web assets (`index.html`, `index.css`, `index.js`, `onboarding.html`).
- Run native host C unit tests (`cmake -S tests -B tests/build -G Ninja`, `cmake --build tests/build`, `ctest --test-dir tests/build --output-on-failure`) after modifying pure protocol, math, UTF-8/security, or trigger logic (`main/hypex_codec.*`, `main/utf8_sanitize.*`, `main/blind_test_math.h`, `main/web_security.*`, `main/power_logic.h`).

## Git & Security
- Repository: `origin` → `Turbopsych/UsbAmpControl` (public GitHub repository, branch `main`).
- **Never** commit any local `secrets.h`, real Wi-Fi SSIDs/passwords, private LAN IP addresses, packet captures (`captures/`), or generated directories (`build/`, `managed_components/`, `sdkconfig.old`).
