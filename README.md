# DeskWing — Independent Windows 11 + Android Second Display

Independent Windows 11 host (`DeskWingIdd` UMDF 2 virtual display + D3D11/Media Foundation H.264 encoder + WinUI 3 tray/control app) and Android viewer (`com.tabdisplay.viewer` / DeskWing Viewer, Kotlin + Jetpack Compose + SurfaceView + MediaCodec). Does not depend on any third-party virtual display binaries, drivers, identifiers, or wire protocols.

## Repository Layout

- `app/` — Windows 11 WinUI 3 desktop & system tray app (`DeskWing.App`) for one-click connect, QR pairing, settings, and live diagnostics.
- `installer/` — Inno Setup Win32 installer (`DeskWingSetup.iss`) for Microsoft Store Win32 submission (bundles app, host, and signed driver).
- `driver/` — Windows UMDF 2 + IddCx 1.x Indirect Display Driver (`DeskWingIdd`) and shared-surface frame handoff.
- `host/` — Windows H.264 encoder (`deskwing-host.exe`), frame generator / DXGI capture, and transport.
- `viewer/` — Android Kotlin/Compose viewer (DeskWing Viewer) with hardware `MediaCodec` AVC decoder and touch input.
- `protocol/` — Shared binary framing, message definitions, byte-order rules, and AVC Annex-B test vectors.
- `tests/` — Unit tests for protocol framing, bounds checking, coordinate transforms, pairing expiry/revocation, and reconnect state.
- `docs/` — Stage 0 feasibility inventory, driver signing & rollback guide, protocol specification, and Microsoft Store launch guide.
