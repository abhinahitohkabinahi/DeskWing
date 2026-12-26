# DeskWing Microsoft Store release checklist

**Decision: hold submission.** Target a Windows 11 x64 desktop EXE and distribute the Android viewer separately. The first release could offer Mirror and Share an App alone if the driver is delayed. In that case hide Extend setup and exclude the driver from the payload and listing.

See the [UI and functionality audit](launch-audit.md) for privacy blockers and retest steps.

## Evidence from the local preview

| Check | Result |
| --- | --- |
| Windows host and WinUI Release builds | Built successfully |
| Android debug build and unit tests | APK built, 8 of 8 passed |
| Windows Release CTest | Six suites passed three times with the app running. The pipe test now has an isolated name. Driver installation tests simulate Windows responses. |
| Signing | Amyuni x64 INF and DLL passed Microsoft catalog verification. DeskWingIdd remains unsigned. DeskWing executables still need publisher signing. |
| Extend on Windows 11 | Captured a separate 1920×1200 desktop and streamed over loopback. The original monitor count returned after disconnect. |
| Visual QA and hardware streaming | Pending. Windows UI automation failed to capture the window. Android review covered source and build only. |

## Resolve before packaging

- [ ] Check for intermittent missing pipe broadcasts with an idle client. Verify the desktop receives waiting, approval, streaming and disconnect events. Check both reconnect and cancellation. Repeat the [native tests](../README.md#build-from-source).
- [ ] Verify host identity on first connection and on certificate changes. The viewer accepts an empty fingerprint and the discovery hint comes from the network. Test wrong-host rejection and recovery. Keep the listing limited to TLS until mutual authentication is demonstrated.
- [ ] Decide how consumers will connect. USB currently requires debugging and an SDK-specific ADB path. Offer a clear Wi-Fi first run and actionable missing-tool errors. Test with no Android SDK installed.
- [ ] Validate [automatic display setup](driver-signing-rollback.md) with a production-signed package. Test first install, repair, restart, actual display arrival and removal, and uninstall.
- [ ] Verify uninstall with the app running and after a clean exit. Confirm that existing displays and unrelated ADB mappings remain intact.
- [ ] Use one version across the app, installer and support reports. Review redistribution rights and third-party notices. Decide on a repository license before inviting reuse.

## Test on real devices

| Scenario | Acceptance check |
| --- | --- |
| First launch | At 100%, 150% and 200% scaling, check narrow windows, both themes, keyboard focus, Narrator labels, Help expanders and visible primary actions. |
| Mirror and app sharing | Select a second monitor, resize or close the shared window, lock the PC and resume. Check privacy, orientation, audio mute and touch alignment. |
| Extend | On a clean Secure Boot PC, activate the signed driver, drag a window to the second display and disconnect. Confirm desktop recovery after sleep, reboot and uninstall. |
| Viewer | Test small and large screens, rotation, gesture help, keyboard, clipboard consent, resync and disconnect on USB and Wi-Fi. |
| Failure paths | Deny approval, unplug USB, interrupt Wi-Fi and reconnect. Check that progress clears and no session survives dismissal. |

## Prepare a release candidate

1. Build the [Windows host](../README.md#build-from-source) and sign it. The standard package offers Amyuni as an optional component. Review its advertising behavior and license against Store requirements before submission. For the alternative first-party driver, follow the [signing guide](driver-signing-rollback.md).
2. Publish the app to build/app/publish. Inno excludes the staged driver directory and host executable and uses the dedicated build outputs. Verify the final payload.
3. Sign the app, host and setup helper. Verify driver catalog membership for the INF and DLL. Inno Setup checks INF trust through the helper. Windows validates the driver package during installation.

```powershell
# Example version for a full driver-enabled release
iscc /DAppVersion=1.0.0.0 /DReleaseBuild=1 installer\DeskWingSetup.iss
```

4. Sign and timestamp the final installer. Verify the exact shipped files. Test offline install with `/VERYSILENT /SUPPRESSMSGBOXES /NORESTART`, upgrade, repair, silent uninstall and failed-install rollback in a disposable clean VM. Record exit codes, restart behavior and driver state.
5. Host the standalone installer at an immutable, versioned HTTPS URL. Use a new URL for each update. Follow [Microsoft’s EXE submission instructions](https://learn.microsoft.com/en-us/windows/apps/publish/publish-your-app/msi/upload-app-packages).

## Partner Center handoff

- [ ] Reserve the name and verify publisher identity. Provide a signed Android release, stable download URL and supported version combinations.
- [ ] Publish support and privacy pages covering display capture, audio, input, clipboard, device identifiers, local logs, retention and deletion. Review actual data flows before making privacy claims.
- [ ] Capture real screenshots with sample data. Include the connection screen, approved session and viewer controls. Show Extend only if enabled in the submitted build.
- [ ] Complete listing assets, age ratings, markets, pricing and system requirements. Include a two-device reviewer walkthrough, viewer link, silent switches, return codes and recovery steps. Submit only after reviewing the final package.
