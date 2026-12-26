param(
    [switch]$SignTest,
    [switch]$PrepareSubmission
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

if (!$PrepareSubmission -and (Test-Path $toolsetPath) -and (Test-Path $msbuild)) {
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
    if ($PrepareSubmission) {
        $submission = Join-Path (Split-Path $outDir) "driver-submission"
        $outDir = Join-Path $submission "DeskWingIdd"
    }
    New-Item -ItemType Directory -Force -Path $outDir | Out-Null

    $clCmd = "`"$vcvars`" && cl /nologo /std:c++17 /W4 /O2 /EHsc /DUNICODE /D_UNICODE /D_AMD64_ /DUMDF_VERSION_MAJOR=2 /DUMDF_VERSION_MINOR=33 /DIDDCX_VERSION_MAJOR=1 /DIDDCX_VERSION_MINOR=2 /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A000010 /I`"$kitRoot\Include\wdf\umdf\2.33`" /I`"$kitRoot\Include\$kitVer\um\iddcx\1.2`" /I`"$kitRoot\Include\$kitVer\km`" /I`"$kitRoot\Include\$kitVer\shared`" /I`"$kitRoot\Include\$kitVer\um`" /Fo`"$outDir\Driver.obj`" /c `"$PSScriptRoot\Driver.cpp`" && link /nologo /DLL /OUT:`"$outDir\DeskWingIdd.dll`" /SUBSYSTEM:WINDOWS /MACHINE:X64 `"$outDir\Driver.obj`" `"$kitRoot\Lib\wdf\umdf\x64\2.33\WdfDriverStubUm.lib`" `"$kitRoot\Lib\$kitVer\um\x64\iddcx\1.2\IddCxStub.lib`" d3d11.lib dxgi.lib avrt.lib ntdll.lib mincore.lib"
    if ($PrepareSubmission) {
        $clCmd = $clCmd.Replace('cl /nologo', 'cl /nologo /Z7').Replace('link /nologo', "link /nologo /DEBUG:FULL /OPT:REF /OPT:ICF /INCREMENTAL:NO /PDBALTPATH:DeskWingIdd.pdb /PDB:`"$outDir\DeskWingIdd.pdb`"")
    }
    cmd /c $clCmd
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    Copy-Item "$PSScriptRoot\DeskWingIdd.inf" "$outDir\DeskWingIdd.inf" -Force
    $stampinf = "$kitRoot\bin\$kitVer\x64\stampinf.exe"
    if (Test-Path $stampinf) {
        & $stampinf -f "$outDir\DeskWingIdd.inf" -a "amd64" -u "2.33.0" | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "StampInf failed ($LASTEXITCODE)" }
    } else {
        throw "StampInf is required for DeskWingIdd.inf"
    }
    & "$kitRoot\Tools\$kitVer\x64\infverif.exe" /w "$outDir\DeskWingIdd.inf"
    if ($LASTEXITCODE -ne 0) { throw "InfVerif failed ($LASTEXITCODE)" }
    & "$kitRoot\bin\$kitVer\x86\Inf2Cat.exe" "/driver:$outDir" /os:10_CO_X64,10_NI_X64,10_GE_X64 /uselocaltime
    if ($LASTEXITCODE -ne 0) { throw "Inf2Cat failed ($LASTEXITCODE)" }
    Write-Host "Built $outDir\DeskWingIdd.dll"
}

if ($PrepareSubmission) {
    # Never overwrite the production payload or touch a publisher key.
    & "$kitRoot\Tools\$kitVer\x64\infverif.exe" /h "$outDir\DeskWingIdd.inf"
    if ($LASTEXITCODE -ne 0) { throw "Hardware INF validation failed" }
    $files = 'DeskWingIdd.inf', 'DeskWingIdd.dll', 'DeskWingIdd.pdb', 'deskwingidd.cat'
    Push-Location $submission
    try {
        $cab = 'DeskWingIdd-x64-unsigned.cab'
        $directives = @(
            '.OPTION EXPLICIT'
            ".Set CabinetNameTemplate=$cab"
            '.Set DiskDirectoryTemplate=.'
            '.Set MaxDiskSize=0'
            '.Set Cabinet=on'
            '.Set Compress=on'
            '.Set CompressionType=MSZIP'
            '.Set DestinationDir=DeskWingIdd'
        )
        $directives += $files | ForEach-Object { "DeskWingIdd\$_" }
        Set-Content -Path package.ddf -Value $directives -Encoding ascii
        & makecab.exe /F package.ddf
        if ($LASTEXITCODE -ne 0) { throw "MakeCab failed" }
        $check = New-Item -ItemType Directory -Path ([guid]::NewGuid().ToString())
        & expand.exe -F:* $cab $check.FullName
        if ($LASTEXITCODE -ne 0) { throw "CAB extraction failed" }
        foreach ($file in $files) {
            $source = Get-FileHash -LiteralPath "DeskWingIdd\$file"
            $extracted = Get-FileHash -LiteralPath (Join-Path $check.FullName "DeskWingIdd\$file")
            if ($source.Hash -ne $extracted.Hash) { throw "CAB mismatch for $file" }
        }
        Write-Host "Verified unsigned test CAB at $submission\$cab"
    } finally {
        Pop-Location
    }
}

if ($SignTest) {
    Write-Host "Test-signing should be performed only inside an isolated test VM per docs/driver-signing-rollback.md."
}
