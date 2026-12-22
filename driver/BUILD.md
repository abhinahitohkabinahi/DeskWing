# TabDisplayIdd Driver Build Instructions (Isolated Test VM)

## Prerequisites (Test/Build VM only)
1. Visual Studio 2022 with Desktop C++ x64 toolset.
2. Windows SDK `10.0.26100.0`.
3. Windows Driver Kit (WDK) matching `10.0.26100.0` (provides `IddCx.h`, `wdf.h`, `IddCxStubs.lib`).

## Build (x64 Release)
Open **x64 Native Tools Command Prompt for VS 2022** in `driver/` and run:
```powershell
msbuild TabDisplayIdd.vcxproj /p:Configuration=Release /p:Platform=x64
```
Or compile directly with WDK include/lib paths:
- Include: `$(WDKContentRoot)Include\10.0.26100.0\um\iddcx\1.2`, `$(WDKContentRoot)Include\wdf\umdf\2.33`
- Libs: `IddCxStubs.lib`, `d3d11.lib`, `dxgi.lib`, `avrt.lib`

## Install & Verify (Isolated Test VM)
See [docs/driver-signing-rollback.md](../docs/driver-signing-rollback.md).
