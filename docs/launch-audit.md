# DeskWing launch audit · 23 December 2026

**Hold the public release.** The lowest-risk first release is Mirror Display in view-only mode, with audio off. Ship it only after fixing pairing, diagnostics and packaging and completing the device checks below.

## Findings from source review

These findings trace UI actions to implementation. The checks in the last column still need to run on release hardware.

| Priority | Finding and evidence | Check before release |
| --- | --- | --- |
| Blocker | **Muted can still transmit sound.** The Windows active switch saves a preference in MainWindow.xaml.cs, OnActiveAudioToggled. The host only reads the audio flag on startup. Audio capture uses the default Windows output, including other apps, even during Share an App (host/main.cpp 1127–1140 and audio_capture.cpp 41–64). Forwarding defaults on. | Start with sound off. Require explicit consent for system audio. Mute during playback and confirm audio packets stop before showing Muted. |
| Blocker | **App sharing can control other windows.** The host checks session permission and desktop lock, then uses global SendInput without checking the selected window under the pointer or keyboard focus (host/main.cpp 825–849 and input_injector.cpp 12–116). | Make app sharing view-only until input is confined. Cover the shared app with another window and change focus. No clicks or text should reach it. |
| Blocker | **Users cannot compare codes before approval.** Windows shows the code while waiting. Viewer gets it in the successful response and then says Verified (host/session_handler.hpp 156–177, MainActivity.kt 1455–1504). LAN fingerprint matching also permits an empty prefix and discovery supplies its own hint (LanDiscovery.kt 41–51, 80–85). | Show comparable identities before approval on both screens. Test a different PC with the same name, a changed certificate, a declined request and a timeout. |
| Blocker | **Export Redacted Log writes raw lines.** MainWindow.xaml.cs logs the USB serial at 1696 and exports the whole buffer at 1747. Host output and local paths also enter this buffer. | Export only approved fields and test with distinctive sample identifiers, paths and device names. Inspect the resulting file. |
| High | **Display choices overpromise.** Position updates the diagram, and scaling is saved without being applied. The driver advertises two landscape modes at 60 Hz (driver/Driver.cpp 411–429). The UI offers portrait and 30/120 Hz. | Hide unsupported options or apply and read back the actual Windows configuration. Distinguish stream FPS from display refresh. |
| High | **USB first run can stall.** The default selects USB and expects a specific SDK path. RunAdbArgs drains output synchronously before its five-second wait. | Offer Wi-Fi when tools are absent. Test unavailable, slow, unauthorized and multiple devices while keeping Cancel responsive. |
| High | **Viewer cancellation race.** In MainActivity.kt 1379–1398 the connection can finish after Cancel and assign a stale socket. The cleanup at 1617 skips superseded attempts. TLS has a connect timeout but no handshake read timeout. | Cancel during connection, immediately select a different PC and confirm only the new connection remains. Interrupt Wi-Fi and verify retry stops on dismissal. |
| High | **Narrow windows risk clipped controls.** MainWindow.xaml 99–101 disables horizontal scrolling. Six settings buttons occupy a single horizontal stack at 810–817. Sidebar width changes based on the remaining content width (MainWindow.xaml.cs 252–264), which can cause repeated layout changes near the threshold. | Resize slowly at 100%, 150% and 200% scaling. Reach About, Advanced and all approval actions with keyboard and Narrator in both themes. |

## Distribution and verification

**Installer follow-up** � The original packaging findings below describe the pre-fix build. [Current setup and test results](driver-signing-rollback.md) supersede those findings. A live signed installation is still pending.

- **Extend on this PC, 24 December follow-up.** The running Release folder contains the INF, DLL and unsigned catalog. Both Windows display device and driver package queries completed successfully with zero DeskWing matches. The host reported an inactive broker interface. The installer can bundle the files, but its PnPUtil call targets matching devices. Add an installation step to create the root device once, bind the signed package and verify the interface before declaring success. See [Microsoft's PnPUtil reference](https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/pnputil-command-syntax) and [device creation sequence](https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/devcon-install).
- Android release assembly and lint ultimately passed with zero errors and nine warnings, including a missing launcher icon and custom trust manager warnings. The APK is unsigned. Browser viewer and hotspot changes appeared after the initial audit and need separate testing. Source line numbers below and above refer to the audited snapshot.

- The Windows app, host, driver catalog and both existing setup executables reported NotSigned. The installer checks file presence, bundles the driver when found, kills processes by name and uses a source INF path for removal. See installer/DeskWingSetup.iss 28–30 and 77–85. Test a clean install, upgrade and removal in a disposable VM. Exclude Extend and its payload until signed driver installation and removal pass.
- Android declares 0.1.0-dev without release signing configuration. Windows About lacks a version. Align the shipped versions, privacy notice, viewer download and support instructions. See [release checklist](microsoft-store-launch.md).
- Windows Release host and UI built. All five native suites passed three times, including PipeTests. The earlier timeout did not recur. Android debug APK and eight protocol tests passed. These do not exercise the full approval or streaming UI.
- Desktop capture failed twice with a window ownership mismatch. No visual sign-off or live stream was completed. Test small and large Android screens, portrait and landscape, touch alignment, keyboard, clipboard, lock, sleep, reconnect and disconnect on USB and Wi-Fi. Check a long device name and two different devices in succession.

## Changes made during review

Removed the preset Samsung names and model lookup. Viewer supplies the connected name. Idle screens use generic labels. The resolution menu now names the two presets explicitly. The Android receiver still requires Android 10 or later. Arbitrary native resolutions and other receiver platforms remain outside the verified feature set.
