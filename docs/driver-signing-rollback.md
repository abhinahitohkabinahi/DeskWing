# Display driver setup and verification

## Standard Windows 11 x64 installer

Build the Release host and publish the app. Run `iscc /DReleaseBuild=1 installer\DeskWingSetup.iss`. The default package pins the [Amyuni files and notice](../third_party/amyuni/) by SHA-256. Verify the INF and DLL separately with `signtool verify /kp /c third_party\amyuni\usbmmidd.cat <file>`. Select Extend during setup only after accepting the advertising disclosure. Silent setup skips this option on a fresh install unless explicitly selected with `/TASKS=extend`.

With all sessions disconnected, run `build\tests\Release\driver_broker_tests.exe --live` and `tests\extend_stream.ps1 -HostExe "C:\Program Files\DeskWing\deskwing-host.exe"`. Verify a separate desktop, video delivery and removal after disconnect. Repeat setup and confirm a single DeskWing-owned device. Use a disposable clean PC for uninstall and reboot tests. Driver staging may survive a subsequent setup failure.

## Alternative first-party DeskWingIdd driver

### Earlier DeskWingIdd results

The Windows 11 x64 driver passed InfVerif /w and /h and Inf2Cat. The catalog is unsigned. A non-installing Inno Setup run extracted all three files and returned setup exit 7 with helper error 577. Release compilation rejected the same package. No Windows driver was installed. The live test stopped at its adapter check with exit 2.

Six native suites passed three consecutive times. DriverInstallTests uses simulated Windows calls for first install, repair, duplicate detection, signature rejection, registration failure, restart and cleanup. The ordinary broker test covers an absent device. Neither test establishes a successful signed installation.

## Release build

1. Run `.\driver\build_driver.ps1` with the WDK installed. The direct compiler path stages the DLL, stamped INF and unsigned catalog in build/driver. For a Visual Studio WDK project build, stage the matching output files there. Preserve originals separately before rebuilding.
2. Obtain the production package via the [Microsoft hardware dashboard](https://learn.microsoft.com/en-us/windows-hardware/drivers/dashboard/). Place the returned DLL, INF and CAT together in build/driver. Do not regenerate the catalog after signing. Verify the signature and both member hashes with SignTool.
3. Build the Release host, including deskwing-driver-setup.exe, and publish the desktop app as described in the README. Sign the helper, host and UI. Build with Inno Setup 6 and sign the resulting installer.

~~~powershell
signtool verify /kp /c build\driver\deskwingidd.cat build\driver\DeskWingIdd.inf
signtool verify /kp /c build\driver\deskwingidd.cat build\driver\DeskWingIdd.dll
iscc /DReleaseBuild=1 /DUseDeskWingIdd=1 installer\DeskWingSetup.iss
~~~

For a non-installing preflight, compile with /DDriverPreview=1 instead. Run with /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /LOG=setup.log. This variant always stops before copying application files. Inspect the helper result in the log. A result of 0 means the INF passed verification. Error 577 means trust failed. The driverless development variant uses /DDriverless=1.

## Signed driver test on a disposable Windows 11 x64 PC

Keep Secure Boot and normal signature enforcement enabled. Record the existing display inventory. Close active sessions. Run the signed full installer with logging. Setup verifies the INF before registering a root device, reuses an existing exact hardware ID, calls [DiInstallDriverW](https://learn.microsoft.com/en-us/windows/win32/api/newdev/nf-newdev-diinstalldriverw) and polls the driver for successful adapter initialization. If setup reports a required restart, restart before testing.

~~~powershell
& "$env:ProgramFiles\DeskWing\driver\deskwing-driver-setup.exe" status
.\build\tests\Release\driver_broker_tests.exe --live
~~~

Run the live test as an ordinary user with no active session. It creates a temporary display, checks Windows display bounds and removes it. Require exit 0. Verify Extend in the app with a real viewer, move a window across, disconnect and confirm the desktop recovers. Repeat setup twice and verify only one DeskWing adapter exists.

## Removal and failure cases

Uninstall via Windows Installed Apps. Verify that the DeskWing adapter and its driver package are gone and other devices are unchanged. During failed binding or adapter startup, the helper attempts to remove only a newly created device. It preserves an existing device on repair failure. Driver staging can survive a later application installation failure. Check the driver store and setup log after cancellation or rollback. Restore the VM snapshot after testing.
