# Stage 0 Feasibility Inventory

**Date:** 2026-12-15  
**Host OS:** Windows 11 Home (Build 26300)

## 1. Windows Toolchain

| Component | Status | Path / Version |
|---|---|---|
| Visual Studio Build Tools 2022 | Installed | `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools` |
| MSVC C++ Compiler | Installed | `14.44.35207` (`cl.exe` x64) |
| MSBuild | Installed | `MSBuild\Current\Bin\amd64\MSBuild.exe` |
| Windows SDK | Installed | `10.0.22621.0`, `10.0.26100.0` |
| `signtool.exe` | Installed | `C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\signtool.exe` |
| Windows Driver Kit (WDK / `IddCx.h`) | **Missing** | Required to compile `driver/` (`IddCx` UMDF 2). Install WDK matching `10.0.26100.0` on build/test VM. |
| CMake / Ninja / Git | Installed | `cmake`, `ninja`, `git` in PATH |

## 2. Android Toolchain & Hardware

| Component | Status | Path / Version |
|---|---|---|
| `ANDROID_HOME` | Configured | `C:\Users\sssou\AppData\Local\Android\Sdk` |
| Android Platforms | Installed | `android-34`, `android-35`, `android-36`, `android-37.0` |
| Android Build-Tools | Installed | `35.0.0`, `36.0.0`, `36.1.0`, `37.0.0` |
| JDK | Installed | Microsoft JDK `17.0.8.7-hotspot` |
| ADB | Installed | `platform-tools\adb.exe` |
| Target Tablet | Connected | Samsung Galaxy Tab S9 (`SM_X710`, serial `RZ2Y900A2ER`, USB + Wi-Fi ADB) |

## 3. USB Bindings & Coexistence Observations

- `USB\VID_18D1&PID_2D01\RZ2Y900A2ER` (`SAMSUNG Mobile USB Composite Device`) is active in Android Open Accessory (AOA) + ADB mode.
- `USB\VID_18D1&PID_2D01&ADB\...` is bound to `SAMSUNG Android ADB Interface`.
- `USB\VID_18D1&PID_2D01&MS_COMP_MTP&SAMSUNG_ANDROID\...` is currently bound to `spacedesk Android USB Device`.
- **Policy:** Keep existing spacedesk installation intact. Never silently replace its USB interface binding. Direct USB AOA tests for TabDisplay require a user-approved test window with spacedesk USB handling paused, or an isolated test host.
