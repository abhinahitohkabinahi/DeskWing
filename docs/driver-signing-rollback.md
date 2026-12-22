# Driver Signing and Rollback Guide (`TabDisplayIdd`)

## 1. Safety Policy (Daily PC vs. Test Machine)

- **Never** disable Secure Boot, enable `bcdedit /set testsigning on`, or install unsigned/test-signed drivers on the daily PC.
- All driver installation and UMDF2/IddCx testing must run on an **isolated test VM or dedicated test machine** (e.g., Hyper-V Windows 11 VM with Enhanced Session off / discrete test PC).

## 2. Signing Options

1. **Development / Isolated Test VM (Test Signing)**
   - Create a self-signed code-signing cert in the test VM's LocalMachine `Root` and `TrustedPublishers` stores (or use WDK `MakeCert` / PowerShell `New-SelfSignedCertificate -Type CodeSigningCert`).
   - Sign `TabDisplayIdd.dll` and `TabDisplayIdd.cat` (`inf2cat` + `signtool sign /fd SHA256`).
   - Enable `bcdedit /set testsigning on` **only inside the isolated test VM**.
2. **Public Release (Attestation / WHQL Signing)**
   - Package the UMDF 2 driver + INF + CAT into a `.cab` file.
   - Sign the `.cab` with an EV/OV code-signing certificate registered with the Microsoft Partner Center Hardware Dashboard.
   - Submit for Windows Hardware Compatibility / Attestation signing (Windows 11 x64) per Microsoft's [Driver Signing for Public Release](https://learn.microsoft.com/en-us/windows-hardware/drivers/develop/signing-a-driver-for-public-release).
   - Distribute the Microsoft-signed `.cat` and driver binaries via an MSI/installer using `pnputil /add-driver TabDisplayIdd.inf /install`.

## 3. Clean Install & Rollback Procedure

### Install (Test VM)
```powershell
pnputil /add-driver .\TabDisplayIdd.inf /install
```
Verify device arrival only occurs after host negotiation via the UMDF software device interface / `SwDeviceCreate`.

### Rollback / Uninstall
1. Close the TabDisplay broker (`tabdisplay-host.exe`) so all software-created monitor devices are unplugged cleanly.
2. Remove the driver package and delete it from the Driver Store:
```powershell
# Find the oemXX.inf published name
pnputil /enum-drivers | Select-String -Context 2,3 "TabDisplayIdd"
# Uninstall device and delete driver package
pnputil /delete-driver oemXX.inf /uninstall /force
```
3. Verify via `Get-PnpDevice | Where-Object FriendlyName -match "TabDisplay"` that no ghost display or device node remains, and confirm ordinary USB & primary display topology are unchanged.
