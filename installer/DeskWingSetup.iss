; DeskWingSetup.iss - DeskWing Windows Installer (App + Host + Virtual Display Driver)
; Requires Inno Setup 6.x (iscc.exe)
; Standard build (auto-bundles built driver if present): iscc /DAppVersion=1.0.0.0 installer\DeskWingSetup.iss
; Strict signed release build:                            iscc /DAppVersion=1.0.0.0 /DReleaseBuild=1 installer\DeskWingSetup.iss

#ifndef AppVersion
  #define AppVersion "1.0.0.0"
#endif

#ifndef ReleaseBuild
  #define ReleaseBuild 0
#endif

#ifexist "..\build\driver\DeskWingIdd.inf"
  #ifexist "..\build\driver\DeskWingIdd.dll"
    #ifexist "..\build\driver\deskwingidd.cat"
      #define HasDriver 1
    #else
      #define HasDriver 0
    #endif
  #else
    #define HasDriver 0
  #endif
#else
  #define HasDriver 0
#endif

#if ReleaseBuild == 1
  #if HasDriver == 0
    #error "ReleaseBuild=1 requires signed build\driver\DeskWingIdd.inf, DeskWingIdd.dll, and deskwingidd.cat"
  #endif
  #define InstallerVariant "x64"
#elif HasDriver == 1
  #define InstallerVariant "x64-with-driver"
#else
  #define InstallerVariant "x64-driverless-dev"
#endif

[Setup]
AppId={{8F6E1D92-4C3A-4B8F-9A1E-7C2D5F0E3B11}
AppName=DeskWing
AppVersion={#AppVersion}
AppPublisher=DeskWing
DefaultDirName={autopf}\DeskWing
DefaultGroupName=DeskWing
UninstallDisplayIcon={app}\DeskWing.App.exe
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
PrivilegesRequired=admin
OutputDir=..\build\installer
OutputBaseFilename=DeskWingSetup-{#AppVersion}-{#InstallerVariant}

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Files]
Source: "..\build\app\publish\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\build\host\Release\deskwing-host.exe"; DestDir: "{app}"; Flags: ignoreversion
#if HasDriver == 1
Source: "..\build\driver\DeskWingIdd.inf"; DestDir: "{app}\driver"; Flags: ignoreversion
Source: "..\build\driver\DeskWingIdd.dll"; DestDir: "{app}\driver"; Flags: ignoreversion
Source: "..\build\driver\deskwingidd.cat"; DestDir: "{app}\driver"; Flags: ignoreversion
#endif

[Icons]
Name: "{group}\DeskWing"; Filename: "{app}\DeskWing.App.exe"
Name: "{autodesktop}\DeskWing"; Filename: "{app}\DeskWing.App.exe"; Tasks: desktopicon

[Tasks]
Name: "desktopicon"; Description: "Create a &desktop shortcut"; GroupDescription: "Additional icons:"; Flags: unchecked

[Run]
#if HasDriver == 1
Filename: "{sys}\pnputil.exe"; Parameters: "/add-driver ""{app}\driver\DeskWingIdd.inf"" /install"; Flags: runhidden waituntilterminated; StatusMsg: "Installing DeskWing virtual display driver..."
#endif
Filename: "{app}\DeskWing.App.exe"; Description: "Launch DeskWing"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "{sys}\taskkill.exe"; Parameters: "/F /IM deskwing-host.exe"; Flags: runhidden waituntilterminated; RunOnceId: "KillHost"
Filename: "{sys}\taskkill.exe"; Parameters: "/F /IM DeskWing.App.exe"; Flags: runhidden waituntilterminated; RunOnceId: "KillApp"
#if HasDriver == 1
Filename: "{sys}\pnputil.exe"; Parameters: "/delete-driver ""{app}\driver\DeskWingIdd.inf"" /uninstall /force"; Flags: runhidden waituntilterminated; RunOnceId: "UninstallIdd"
#endif
