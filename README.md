<div align="center">

# DeskWing

### Turn any device into a second screen for Windows 11.

Stream Windows video & audio over **USB** or **Wi-Fi** to Android phones, tablets, Android TV, or any modern web browser — with full touch, trackpad, and keyboard control.

<p>
  <img src="https://img.shields.io/badge/Windows_11-x64-2458D3?style=flat-square&logo=windows&logoColor=white" alt="Windows 11 x64" />
  <img src="https://img.shields.io/badge/Android-10+-22C55E?style=flat-square&logo=android&logoColor=white" alt="Android 10+" />
  <img src="https://img.shields.io/badge/Web_Viewer-Zero_Install-41E6CC?style=flat-square&labelColor=1A202B" alt="Web Viewer" />
  <img src="https://img.shields.io/badge/Stream-H.264_%C2%B7_TLS-1A202B?style=flat-square&labelColor=232B3A" alt="H.264 and TLS" />
  <img src="https://img.shields.io/badge/Status-Developer_Preview-F59E0B?style=flat-square&labelColor=1A202B" alt="Developer Preview" />
</p>

<p>
  <a href="#display-modes">Display modes</a> ·
  <a href="#first-connection">First connection</a> ·
  <a href="#how-it-works">How it works</a> ·
  <a href="#build-from-source">Build from source</a> ·
  <a href="#troubleshooting">Troubleshooting</a> ·
  <a href="docs/microsoft-store-launch.md">Store roadmap</a>
</p>

<br />

<img src="docs/images/hero-banner.jpg" alt="DeskWing connecting a Windows 11 desktop monitor to an Android tablet and smartphone" width="100%" />

</div>

<br />

> [!IMPORTANT]
> **Developer preview** · Windows 11 x64 host. **Mirror Display** and **Share an App** work without a driver. For **Extend Display**, select the optional Amyuni driver during setup (its free version may open an advertising page). The Microsoft Store release is pending.

## Display modes

<p align="center">
  <img src="docs/images/display-modes.jpg" alt="Three DeskWing display modes side by side: Mirror Display, Share an App, and Extend Display" width="100%" />
</p>

| Mirror Display | Share an App | Extend Display |
| :--- | :--- | :--- |
| Show the exact same screen on a second device. | Keep a single open window in view (great for docs or dashboards). | Drag windows onto a dedicated virtual desktop surface. |
| **No driver needed** · Pick any monitor | **No driver needed** · Pick any window | **Optional Amyuni driver** · Select during setup |

## What DeskWing includes

| Feature | Details |
| :--- | :--- |
| **Low-latency H.264 streaming** | Hardware-encoded video from Windows with MediaCodec decoding on Android. |
| **Direct LAN or USB** | Stream over Wi-Fi (TLS) with LAN discovery, built-in hotspot support, or a wired USB ADB tunnel. |
| **Two-way control** | Touch, trackpad, keyboard input, and resync right from the viewer. |
| **Live audio** | Built-in WASAPI system audio streaming to the Android viewer. |
| **Zero-install Web Viewer** | Open `http://<pc-ip>:28261/` in Chrome, Edge, or Brave — standalone or alongside Android. |
| **No cloud relay** | Traffic stays directly between your PC and your second screen. |

## Supported devices

| Second screen | How to connect | Status |
| :--- | :--- | :---: |
| **Android 10+ phone or tablet** | Native APK over Wi-Fi (TLS) or USB (ADB tunnel) | Ready |
| **Android TV / Google TV / Fire TV** | Same APK with Leanback TV launcher | Ready |
| **Windows / Linux / Chromebook / Raspberry Pi / Smart TV** | Built-in Web Viewer (`http://<pc-ip>:28261/`) | Ready |
| **iPhone / iPad / macOS** | Planned | Roadmap |

## First connection

[Build both apps](#build-from-source), run DeskWing on Windows, and install the debug APK on your Android device. Use a non-sensitive test window for your first session.

<details open>
<summary><strong>Wi-Fi · Connect without a cable</strong></summary>

1. Join the same trusted private network on both devices.
2. On Windows, choose **Wi-Fi → Mirror Display**, pick a monitor, and click **Start Mirroring**.
3. Open **DeskWing Viewer** on Android, select your PC, and connect.
4. Approve only the request you initiated. Disconnect if the device is unfamiliar.

> **Security note:** Wi-Fi uses TLS. Manual entry allows an empty certificate fingerprint, and discovery supplies its own fingerprint hint. Host identity verification still needs work — avoid public networks.

</details>

<details>
<summary><strong>USB · Set up the ADB tunnel</strong></summary>

1. Install Android SDK Platform-Tools. Windows looks for `%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe`.
2. Enable USB debugging, plug in a data cable, and authorize your PC on the unlocked device.
3. In **Settings → Advanced**, choose **Scan ADB** and select your device.
4. Choose **USB Cable → Mirror Display → Start Mirroring**. Connect in Viewer and approve on Windows.

Disable USB debugging when you no longer need it.

</details>

<details>
<summary><strong>Web Viewer · Use any browser (no APK required)</strong></summary>

1. Start a session on Windows over your trusted private network.
2. On your second device, open `http://<pc-ip>:28261/` in Chrome, Edge, or Brave.
3. Use it standalone or alongside an Android viewer.

</details>

### Controls during a session

Tap the viewer's status pill to open controls:

- **Gestures** — view touch and trackpad instructions.
- **Keyboard** — type directly on the PC (check the focused window first).
- **Resync** — refresh a stale frame.
- **Disconnect** — end the active session cleanly.

## How it works

<p align="center">
  <img src="docs/images/architecture.svg" alt="DeskWing end-to-end streaming architecture from Windows 11 host to Android and web viewers" width="100%" />
</p>

Explore the codebase:
- [Desktop UI (`app/DeskWing.App`)](app/DeskWing.App) — WinUI 3 app, tray icon, theme manager, and hotspot helper.
- [Windows host (`host`)](host) — DXGI/window capture, H.264 encoder, audio capture, TLS, USB, and Web Viewer server.
- [Virtual driver (`driver`)](driver) — Optional virtual display integration ([build guide](driver/BUILD.md)).
- [Android viewer (`viewer`)](viewer/app/src/main/java/com/tabdisplay/viewer) — MediaCodec decoder, audio playback, LAN discovery, and TV support.
- [Wire protocol (`docs/protocol.md`)](docs/protocol.md) · [Test suite (`tests`)](tests) · [Design spec (`docs/design-spec.md`)](docs/design-spec.md).

## Build from source

**Requirements:** Visual Studio 2022 (Desktop development with C++), Windows SDK, CMake 3.20+, .NET 8 SDK, JDK 17, and Android SDK 35.

```powershell
# 1. Build the Windows C++ host first (the desktop app copies it on publish)
cmake -S host -B build/host -G "Visual Studio 17 2022" -A x64
cmake --build build/host --config Release

# 2. Publish the WinUI 3 desktop app
dotnet publish app/DeskWing.App/DeskWing.App.csproj -c Release -p:Platform=x64 -r win-x64 --self-contained true -o build/app/publish

# 3. Build the Android viewer APK
.\viewer\gradlew.bat -p viewer assembleDebug

# 4. Launch DeskWing on Windows
.\build\app\publish\DeskWing.App.exe
```

The viewer APK is generated at `viewer/app/build/outputs/apk/debug/app-debug.apk`. Driver development is separate — see [driver/BUILD.md](driver/BUILD.md).

<details>
<summary><strong>Run the Windows & Android test suites</strong></summary>

```powershell
cmake -S tests -B build/tests -G "Visual Studio 17 2022" -A x64
cmake --build build/tests --config Release
ctest --test-dir build/tests -C Release --output-on-failure
.\viewer\gradlew.bat -p viewer testDebugUnitTest
```

See the [release checklist](docs/microsoft-store-launch.md) for open test failures and hardware checks.

</details>

## Troubleshooting

<details>
<summary><strong>Why is my PC missing from Viewer?</strong></summary>

Start mirroring on Windows first. Confirm both devices can reach each other on the same private network (guest Wi-Fi may isolate devices). Check the Windows Firewall rule for the host and leave the firewall enabled.

</details>

<details>
<summary><strong>Why does USB charge but never connect?</strong></summary>

Use a data cable and unlock the device. Run `& "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe" devices -l` in PowerShell — your device must show `device`. If it shows `unauthorized`, approve the prompt on your device. Select the correct transport if multiple entries appear.

</details>

<details>
<summary><strong>Why is Extend Display unavailable?</strong></summary>

Rerun setup, select **Install Amyuni USB Mobile Monitor**, and review the license (Windows requires administrator permission). Check **Settings → Advanced** for driver status. Keep Windows signature enforcement enabled. If another app owns an Amyuni adapter, setup leaves it alone.

</details>

<p align="center">
  <a href="https://github.com/abhinahitohkabinahi/DeskWing/issues/new?template=support.yml">Ask a setup question</a> ·
  <a href="https://github.com/abhinahitohkabinahi/DeskWing/issues/new?template=bug.yml">Report a bug</a>
</p>

<sub>GitHub issues are public. Remove serial numbers, IP addresses, pairing data, and private screen contents before posting.</sub>

---

## Third-party acknowledgment

DeskWing's standard x64 installer includes the optional USB Mobile Monitor virtual display driver (USBMMIDD v2), copyright 2014–2021 Amyuni Technologies Inc. The unmodified x64 driver files come from [Amyuni's distribution](https://www.amyuni.com/downloads/usbmmidd_v2.zip). The free version may prompt you with an advertising page outside Amyuni's control. See the [original license](third_party/amyuni/License.txt), also installed under `amyuni`. DeskWing supplies its own setup helper. Keep this acknowledgment and the complete license with redistributed copies.
