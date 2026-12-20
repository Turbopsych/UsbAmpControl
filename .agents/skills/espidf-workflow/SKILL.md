---
name: espidf-workflow
description: Build, configure, inspect serial ports, and flash the UsbAmpControl ESP32-S3 firmware on Windows using ESP-IDF.
---

# ESP-IDF Build & Flashing Workflow (`UsbAmpControl`)

Use this workflow when building, inspecting serial ports, or flashing the **UsbAmpControl** (`ESP32-S3`) firmware on Windows.

## Environment Activation
PowerShell script execution policy may block dot-sourcing the ESP-IDF profile in a default shell; wrap commands in `powershell.exe -NoProfile -ExecutionPolicy Bypass` (or `cmd /c C:\Espressif\v5.4.4\esp-idf\export.bat`), prepend `git`/`gh`/`mingit` to `PATH`, and enable `ccache`:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -Command {
    $ErrorActionPreference = "Stop"
    $env:Path = "C:\Program Files\Git\cmd;C:\Program Files\GitHub CLI;C:\Espressif\mingit\cmd;$env:Path"
    . "C:\Espressif\tools\Microsoft.v5.4.4.PowerShell_profile.ps1" | Out-Null
    $env:IDF_CCACHE_ENABLE = "1"
    Set-Location C:\dev\UsbAmpControl
    idf.py build
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
```

## Wi-Fi Provisioning (NVS Captive Portal — No `secrets.h` Needed)
- Wi-Fi credentials are stored in NVS (`"wifi_cfg"` namespace) and provisioned exclusively via the mobile captive-portal onboarding page while the `UsbAmpControl-XXXX` Setup SoftAP is active (`http://192.168.4.1/setup`); once on LAN, `http://amp.local/settings` (also aliased at `/setup`) is for LAN Settings (Device Name, OTA), Webhooks, and Diagnostics with Wi-Fi endpoints locked.
- No `main/secrets.h` file is required to build.
- **Public repository warning:** `Turbopsych/UsbAmpControl` is public on GitHub. Never read, stage, or commit any legacy `secrets.h` file, real Wi-Fi credentials, or local LAN IP addresses.

## Building & Embedded Web Assets
`C:\dev\UsbAmpControl` builds directly in place (`build/`, `managed_components/`, `captures/`, and `secrets.h` are git-ignored):
- `idf.py build` – Build firmware (`build/usb_amp_control.bin`) and re-embed `main/index.html`, `main/index.css`, `main/index.js`, `main/settings.html`, and `main/favicon.ico`
- `idf.py size` – Inspect flash and RAM footprint
- `idf.py reconfigure` – Re-run CMake after `CMakeLists.txt` or `sdkconfig` changes
- `idf.py fullclean` – Remove the `build/` directory for a clean rebuild

## Serial Port Detection & Flashing (ESP32-S3)
On dual-USB ESP32-S3 DevKits, one USB port provides USB-UART / JTAG for flashing and serial monitoring, while the USB-OTG port connects to the Hypex Fusion amplifier.

List connected COM ports:
```powershell
Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue |
  Where-Object { $_.Name -match "\(COM\d+\)" } |
  Select-Object Name, DeviceID | Format-Table -AutoSize
```

Flash and open the serial monitor:
```powershell
idf.py -p COMx flash
idf.py -p COMx flash monitor
```
