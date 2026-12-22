# Launching DeskWing to the Microsoft Store

DeskWing uses the **Microsoft Store Win32 Installer (`.exe`)** submission path so a single Store install can deploy the WinUI 3 app, `deskwing-host.exe`, and the signed `DeskWingIdd` UMDF 2 virtual display driver.

## 1. Prerequisites & Accounts
1. **Microsoft Partner Center** developer account (Individual or Company).
2. **Code Signing Certificate** (OV/EV or Azure Trusted Signing) for:
   - Signing `DeskWing.App.exe`, `deskwing-host.exe`, and `DeskWingSetup-*-x64.exe` (`signtool sign /fd SHA256 /tr http://timestamp.digicert.com /td SHA256`).
   - Submitting `DeskWingIdd` `.cab` to the **Microsoft Hardware Dev Center** for **Attestation / WHQL signing** on Windows 11 x64.
3. **Android Viewer Distribution**: Publish `viewer/` (`DeskWing Viewer`) separately on Google Play / GitHub Releases.

## 2. Build Release Artifacts
```powershell
# 1. Build Windows Host
cmake -S host -B build/host -G "Visual Studio 17 2022" -A x64
cmake --build build/host --config Release

# 2. Publish WinUI 3 App (self-contained x64)
dotnet publish app/DeskWing.App/DeskWing.App.csproj -c Release -r win-x64 -o build/app/publish

# 3. Copy WHQL-signed driver files into build/driver/ (from WDK build VM)
#    DeskWingIdd.inf, DeskWingIdd.dll, DeskWingIdd.cat

# 4. Build & Sign Store Installer
iscc /DAppVersion=1.0.0.0 installer\DeskWingSetup.iss
```

## 3. Microsoft Store Win32 Submission Checklist
- **Silent Install/Uninstall:** Verified via `DeskWingSetup-1.0.0.0-x64.exe /VERYSILENT /SUPPRESSMSGBOXES /NORESTART`.
- **Signed Binaries:** Every `.exe`, `.dll`, `.cat`, and the installer itself must carry a valid Authenticode SHA-256 timestamped signature.
- **Privacy Policy URL:** Required in Partner Center (state that screen frames & pairing secrets stay local over USB/LAN and are never uploaded).
- **Store Listing Assets:** App icon (`300x300` PNG), 16:9 screenshots (`1920x1080` showing DeskWing + Galaxy Tab S9 extended desktop), and age rating questionnaire.
- **Submission:** In Partner Center -> **App overview -> Package -> Add Win32 (EXE/MSI) installer**, upload or link the signed HTTPS installer URL, provide `/VERYSILENT /SUPPRESSMSGBOXES /NORESTART` as silent install switches, and submit for certification.
