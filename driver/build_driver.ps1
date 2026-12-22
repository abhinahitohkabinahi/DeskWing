param(
    [switch]$SignTest
)
$ErrorActionPreference = "Stop"

$iddHeader = Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\Include" -Recurse -Filter "IddCx.h" -ErrorAction SilentlyContinue |
    Where-Object { $_.FullName -match '10\.0\.26100\.0\\um\\iddcx\\1\.2' } |
    Select-Object -First 1
if (-not $iddHeader) {
    $iddHeader = Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\Include" -Recurse -Filter "IddCx.h" -ErrorAction SilentlyContinue | Select-Object -First 1
}
if (-not $iddHeader) {
    Write-Error "WDK (IddCx.h) is not installed on this machine."
    exit 1
}

$toolsetPath = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Microsoft\VC\v170\Platforms\x64\PlatformToolsets\WindowsUserModeDriver10.0"
$msbuild = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\amd64\MSBuild.exe"

if ((Test-Path $toolsetPath) -and (Test-Path $msbuild)) {
    & $msbuild "$PSScriptRoot\DeskWingIdd.vcxproj" /p:Configuration=Release /p:Platform=x64
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
} else {
    $vcvars = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
    if (-not (Test-Path $vcvars)) {
        Write-Error "Visual Studio 2022 Build Tools vcvars64.bat not found."
        exit 1
    }
    $kitRoot = "C:\Program Files (x86)\Windows Kits\10"
    $kitVer = "10.0.26100.0"
    $outDir = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\build\driver"))
    New-Item -ItemType Directory -Force -Path $outDir | Out-Null

    $clCmd = "`"$vcvars`" && cl /nologo /std:c++17 /W4 /O2 /EHsc /DUNICODE /D_UNICODE /D_AMD64_ /DUMDF_VERSION_MAJOR=2 /DUMDF_VERSION_MINOR=33 /DIDDCX_VERSION_MAJOR=1 /DIDDCX_VERSION_MINOR=2 /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A000010 /I`"$kitRoot\Include\wdf\umdf\2.33`" /I`"$kitRoot\Include\$kitVer\um\iddcx\1.2`" /I`"$kitRoot\Include\$kitVer\km`" /I`"$kitRoot\Include\$kitVer\shared`" /I`"$kitRoot\Include\$kitVer\um`" /Fo`"$outDir\Driver.obj`" /c `"$PSScriptRoot\Driver.cpp`" && link /nologo /DLL /OUT:`"$outDir\DeskWingIdd.dll`" /SUBSYSTEM:WINDOWS /MACHINE:X64 `"$outDir\Driver.obj`" `"$kitRoot\Lib\wdf\umdf\x64\2.33\WdfDriverStubUm.lib`" `"$kitRoot\Lib\$kitVer\um\x64\iddcx\1.2\IddCxStub.lib`" d3d11.lib dxgi.lib avrt.lib ntdll.lib mincore.lib"
    cmd /c $clCmd
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    Copy-Item "$PSScriptRoot\DeskWingIdd.inf" "$outDir\DeskWingIdd.inf" -Force
    $stampinf = "$kitRoot\bin\$kitVer\x64\stampinf.exe"
    if (Test-Path $stampinf) {
        & $stampinf -f "$outDir\DeskWingIdd.inf" -a "amd64" -u "2.33.0" -v "*" | Out-Null
    }
    Write-Host "Built $outDir\DeskWingIdd.dll"
}

if ($SignTest) {
    Write-Host "Test-signing should be performed only inside an isolated test VM per docs/driver-signing-rollback.md."
}
