; Standard x64 setup offers the Microsoft-signed Amyuni driver as an opt-in.
; /DUseDeskWingIdd=1 selects the original first-party driver instead.
#ifndef UseDeskWingIdd
  #define UseDeskWingIdd 0
#endif
; /DDriverless=1 builds a development package without Extend.
; /DDriverPreview=1 runs a non-installing package preflight.
#ifndef AppVersion
  #define AppVersion "1.0.0.0"
#endif
#ifndef ReleaseBuild
  #define ReleaseBuild 0
#endif
#ifndef Driverless
  #define Driverless 0
#endif
#ifndef DriverPreview
  #define DriverPreview 0
#endif
#if Int(ReleaseBuild) && (Int(Driverless) || Int(DriverPreview))
  #error "Release builds require verified driver files"
#endif
#if Int(Driverless) && Int(DriverPreview)
  #error "Driver preview requires a driver package"
#endif
#define Amyuni (!Int(UseDeskWingIdd) && !Int(Driverless) && !Int(DriverPreview))
#if Int(Driverless)
  #define InstallerVariant "x64-driverless-dev"
#elif Amyuni
  #define InstallerVariant "x64-optional-extend"
  #define Helper SourcePath + "..\build\host\Release\deskwing-amyuni-setup.exe"
  #define PackageDir SourcePath + "..\third_party\amyuni"
  #if Exec(Helper, "verify """ + PackageDir + """", "", 1, 0) != 0
    #error "Build deskwing-amyuni-setup and verify the Amyuni x64 package."
  #endif
  #if LowerCase(GetSHA256OfFile(PackageDir + "\usbmmidd.cat")) != "470149c4cf9970ba59070aa7c9409c9f63a15727de99bab53e7e51f55310779f"
    #error "Unexpected Amyuni catalog"
  #endif
  #if LowerCase(GetSHA256OfFile(PackageDir + "\x64\usbmmIdd.dll")) != "dc135d675127113915a7e5aa9fe57c84edad6be41d0890b265ef124ab26ea9e3"
    #error "Unexpected Amyuni driver DLL"
  #endif
  #if LowerCase(GetSHA256OfFile(PackageDir + "\usbmmIdd.inf")) != "a8750ca15a86742f3012886c9932bb974158cd2d9779cf891c730d976a47726a"
    #error "Unexpected Amyuni INF"
  #endif
  #if LowerCase(GetSHA256OfFile(PackageDir + "\License.txt")) != "44c73fc4110979899dbb5054662de581f7d4350939f19bb2d50574f613314ba2"
    #error "Unexpected Amyuni license"
  #endif
#else
  #define Helper SourcePath + "..\build\host\Release\deskwing-driver-setup.exe"
  #define PackageDir SourcePath + "..\build\driver"
  #if Int(DriverPreview)
    #define InstallerVariant "x64-driver-check-dev"
  #else
    #if Exec(Helper, "verify """ + PackageDir + """", "", 1, 0) != 0
      #error "Missing or untrusted DeskWingIdd driver. Stage the signed package in build\driver and rebuild the host."
    #endif
    #define InstallerVariant "x64-with-driver"
  #endif
#endif

[Setup]
#ifdef IntegrationTest
AppId=DeskWing.LocalValidation
Uninstallable=no
UsePreviousAppDir=no
#else
AppId={{8F6E1D92-4C3A-4B8F-9A1E-7C2D5F0E3B11}
#endif
AppName=DeskWing
AppVersion={#AppVersion}
AppPublisher=DeskWing
DefaultGroupName=DeskWing
UninstallDisplayIcon={app}\DeskWing.App.exe
ArchitecturesAllowed=x64os
MinVersion=10.0.22000
ArchitecturesInstallIn64BitMode=x64compatible
#ifdef IntegrationTest
Compression=none
#elif Int(DriverPreview)
Compression=none
#else
Compression=lzma2/normal
#endif
SolidCompression=yes
WizardStyle=modern
#ifdef IntegrationTest
PrivilegesRequired=admin
DefaultDirName={autopf}\DeskWing-LocalValidation
#elif Int(DriverPreview)
PrivilegesRequired=lowest
DefaultDirName={localappdata}\DeskWing-Preflight
#else
PrivilegesRequired=admin
DefaultDirName={autopf}\DeskWing
#endif
OutputDir=..\build\installer
#ifdef IntegrationTest
OutputBaseFilename=LocalValidation
#else
OutputBaseFilename=DeskWingSetup-{#AppVersion}-{#InstallerVariant}
#endif

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Files]
#if Amyuni
Source: "{#Helper}"; DestDir: "{app}\amyuni"; Tasks: extend; Flags: ignoreversion
Source: "{#PackageDir}\usbmmIdd.inf"; DestDir: "{app}\amyuni"; Tasks: extend; Flags: ignoreversion
Source: "{#PackageDir}\usbmmidd.cat"; DestDir: "{app}\amyuni"; Tasks: extend; Flags: ignoreversion
Source: "{#PackageDir}\x64\usbmmIdd.dll"; DestDir: "{app}\amyuni\x64"; Tasks: extend; Flags: ignoreversion
Source: "{#PackageDir}\License.txt"; DestDir: "{app}\amyuni"; Flags: ignoreversion
#elif !Int(Driverless)
Source: "{#Helper}"; DestDir: "{app}\driver"; Flags: ignoreversion
Source: "..\build\driver\DeskWingIdd.inf"; DestDir: "{app}\driver"; Flags: ignoreversion
Source: "..\build\driver\DeskWingIdd.dll"; DestDir: "{app}\driver"; Flags: ignoreversion
Source: "..\build\driver\deskwingidd.cat"; DestDir: "{app}\driver"; Flags: ignoreversion
#endif

Source: "..\build\app\publish\*"; Excludes: "\driver\*,\deskwing-host.exe"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\build\host\Release\deskwing-host.exe"; DestDir: "{app}"; Flags: ignoreversion
#ifndef IntegrationTest
[Icons]
Name: "{group}\DeskWing"; Filename: "{app}\DeskWing.App.exe"
Name: "{autodesktop}\DeskWing"; Filename: "{app}\DeskWing.App.exe"; Tasks: desktopicon

#endif
[Tasks]
#if Amyuni
Name: "extend"; Description: "Install Amyuni USB Mobile Monitor for Extend Display (may open a third-party advertising page)"; GroupDescription: "Optional display driver from Amyuni Technologies"; Flags: unchecked
#endif
Name: "desktopicon"; Description: "Create a &desktop shortcut"; GroupDescription: "Additional icons:"; Flags: unchecked

[Run]
Filename: "{app}\DeskWing.App.exe"; Description: "Launch DeskWing"; Flags: nowait postinstall skipifsilent

#if !Int(Driverless)
[Code]
var
  DriverReboot: Boolean;
  RemovalReboot: Boolean;

#if Amyuni
var NoticePage: TOutputMsgMemoWizardPage;
procedure InitializeWizard();
var Notice: AnsiString;
begin
  ExtractTemporaryFile('License.txt');
  if not LoadStringFromFile(ExpandConstant('{tmp}\License.txt'), Notice) then RaiseException('Missing driver terms');
  NoticePage := CreateOutputMsgMemoPage(wpSelectTasks, 'Optional Extend Display driver',
    'Amyuni Technologies Inc. supplies USB Mobile Monitor.',
    'This free driver may open a third-party advertising page. Continue to accept the terms below or go back and deselect Extend Display.',
    Notice);
end;

function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := (PageID = NoticePage.ID) and not WizardIsTaskSelected('extend');
end;
#endif

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Code: Integer;
begin
  Result := '';
#if Amyuni
  if not WizardIsTaskSelected('extend') then exit;
  ExtractTemporaryFile('deskwing-amyuni-setup.exe');
  ExtractTemporaryFile('usbmmIdd.inf');
  ExtractTemporaryFile('usbmmidd.cat');
  ExtractTemporaryFile('usbmmIdd.dll');
  if not ForceDirectories(ExpandConstant('{tmp}\x64')) or
     not FileCopy(ExpandConstant('{tmp}\usbmmIdd.dll'), ExpandConstant('{tmp}\x64\usbmmIdd.dll'), False) then begin
    Result := 'Could not stage the Amyuni display driver.';
    exit;
  end;
  if not Exec(ExpandConstant('{tmp}\deskwing-amyuni-setup.exe'), 'install',
#else
  ExtractTemporaryFile('deskwing-driver-setup.exe');
  ExtractTemporaryFile('DeskWingIdd.inf');
  ExtractTemporaryFile('DeskWingIdd.dll');
  ExtractTemporaryFile('deskwingidd.cat');
#if Int(DriverPreview)
  if not Exec(ExpandConstant('{tmp}\deskwing-driver-setup.exe'), 'verify',
#else
  if not Exec(ExpandConstant('{tmp}\deskwing-driver-setup.exe'), 'install',
#endif
#endif
              ExpandConstant('{tmp}'), SW_HIDE, ewWaitUntilTerminated, Code) then
    Result := 'Could not start display setup. ' + SysErrorMessage(Code)
  else begin
    Log(Format('Display driver setup returned %d', [Code]));
    case Code of
#if Int(DriverPreview)
      0: Result := 'Preflight passed. This test package does not install DeskWing.';
#else
      0: DriverReboot := False;
#endif
      3010: DriverReboot := True;
      183: Result := 'Another application owns an Amyuni adapter. Deselect Extend Display to leave that installation unchanged.';
      577: Result := 'Windows could not verify the DeskWing display driver. Obtain a signed DeskWing installer.';
      1460: Result := 'The display driver did not become available. Close DeskWing and retry setup.';
    else
      Result := Format('Display setup failed (%d). ', [Code]) + SysErrorMessage(Code);
    end;
  end;
#if Int(DriverPreview)
  if Result = '' then Result := 'Preflight complete. No changes were made.';
#endif
end;

function NeedRestart(): Boolean;
begin
  Result := DriverReboot;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Code: Integer;
begin
  if CurUninstallStep = usUninstall then begin
#if Amyuni
    if not FileExists(ExpandConstant('{app}\amyuni\deskwing-amyuni-setup.exe')) then exit;
    if not Exec(ExpandConstant('{app}\amyuni\deskwing-amyuni-setup.exe'), 'uninstall',
                ExpandConstant('{app}\amyuni'), SW_HIDE, ewWaitUntilTerminated, Code) then
#else
    if not Exec(ExpandConstant('{app}\driver\deskwing-driver-setup.exe'), 'uninstall',
                ExpandConstant('{app}\driver'), SW_HIDE, ewWaitUntilTerminated, Code) then
#endif
      RaiseException('Could not start display removal. ' + SysErrorMessage(Code));
    Log(Format('Display driver removal returned %d', [Code]));
    RemovalReboot := Code = 3010;
    if (Code <> 0) and not RemovalReboot then
      RaiseException(Format('Display removal failed (%d). ', [Code]) + SysErrorMessage(Code));
  end;
end;

function UninstallNeedRestart(): Boolean;
begin
  Result := RemovalReboot;
end;
#endif
