; Installer for GPU Screen Recorder for Windows (Inno Setup 6).
; Built by build_all.ps1:  ISCC.exe /DAppVersion=0.1.0 installer\gsr-win.iss
; Output: dist\GPU-Screen-Recorder-Setup-<version>.exe

#ifndef AppVersion
  #define AppVersion "0.1.0"
#endif
#define AppName "GPU Screen Recorder"
#define AppExe "gsr-win.exe"
#define Root ".."

[Setup]
AppId={{6F3C2B9A-4D1E-4E7B-9A55-2C8D1F0B7E42}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher=Alan Hexfury
AppCopyright=Alan Hexfury. Ported with Claude (Anthropic). Based on GPU Screen Recorder by dec05eba. GPL-3.0.
AppPublisherURL=https://github.com/BladefuryDev/GPU-Screen-Recorder-Windows
AppSupportURL=https://github.com/BladefuryDev/GPU-Screen-Recorder-Windows/issues
AppUpdatesURL=https://github.com/BladefuryDev/GPU-Screen-Recorder-Windows/releases
AppComments=ShadowPlay-style Instant Replay and recording. By Alan Hexfury, ported with Claude (Anthropic) from GPU Screen Recorder by dec05eba.
DefaultDirName={autopf}\GPU Screen Recorder
DefaultGroupName=GPU Screen Recorder
DisableProgramGroupPage=yes
DisableWelcomePage=no
; Updates: same AppId -> same folder, previous choices pre-ticked, no folder page.
DisableDirPage=auto
UsePreviousTasks=yes
; Terms page (installer\TERMS.txt): friendly terms; the full GPL-3.0 text ships as LICENSE.txt.
LicenseFile={#Root}\installer\TERMS.txt
; Admin: Program Files, and adding the (unsigned) Game Bar widget needs it.
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.19041
; Light or dark like Windows. Pictures from tools\make_installer_art.py, several
; sizes each so Setup can pick the sharpest for the display scaling.
WizardStyle=modern dynamic
WizardImageFile={#Root}\installer\art\wizard-*.png
WizardSmallImageFile={#Root}\installer\art\small-*.png
; Without these, Windows' dark mode would get Inno's built-in pictures.
WizardImageFileDynamicDark={#Root}\installer\art\wizard-*.png
WizardSmallImageFileDynamicDark={#Root}\installer\art\small-*.png
SetupIconFile={#Root}\src\gsr-win.ico
UninstallDisplayIcon={app}\{#AppExe}
UninstallDisplayName={#AppName}
OutputDir={#Root}\dist
OutputBaseFilename=GPU-Screen-Recorder-Setup-{#AppVersion}
Compression=lzma2/max
SolidCompression=yes
; The shortcut, autostart and Game DVR entries belong to the person installing.
UsedUserAreasWarning=no
CloseApplications=yes
RestartApplications=no
VersionInfoVersion={#AppVersion}
VersionInfoDescription={#AppName} Setup

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; GroupDescription: "Shortcuts:"
Name: "autostart"; Description: "Start with Windows (waits in the tray with Instant Replay ready)"; GroupDescription: "Startup:"
Name: "gamebar"; Description: "Add GPU Screen Recorder's controls to Xbox Game Bar (Win+G): save replays, record, settings. You can also add them later in Settings > General."; GroupDescription: "Xbox Game Bar:"; Check: IsWindows11
Name: "gamedvr"; Description: "Turn off Game Bar's own background recording (it records too, costing performance)"; GroupDescription: "Xbox Game Bar:"

[Files]
Source: "{#Root}\build\{#AppExe}"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Root}\build\avcodec-63.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Root}\build\avformat-63.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Root}\build\avutil-61.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Root}\build\swresample-7.dll"; DestDir: "{app}"; Flags: ignoreversion
; avcodec for older NVIDIA drivers (GTX 600 / 700 era); src\ffmpeg_loader.cpp picks it at startup.
Source: "{#Root}\build\legacy\avcodec-63.dll"; DestDir: "{app}\legacy"; Flags: ignoreversion
Source: "{#Root}\widget\out\GsrWidget.msix"; DestDir: "{app}\widget"; Flags: ignoreversion
Source: "{#Root}\build\tools\hotkey_owner\*"; DestDir: "{app}\tools\hotkey_owner"; Flags: ignoreversion recursesubdirs
Source: "{#Root}\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Root}\PORTING_NOTES.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Root}\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "{#Root}\installer\TERMS.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Root}\THIRD_PARTY.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\{#AppExe}"; Comment: "Instant Replay and recording"
Name: "{group}\{#AppName} Settings"; Filename: "{app}\{#AppExe}"; Parameters: "--settings"; Comment: "Settings for GPU Screen Recorder"
Name: "{group}\Uninstall {#AppName}"; Filename: "{uninstallexe}"
Name: "{userdesktop}\{#AppName}"; Filename: "{app}\{#AppExe}"; Tasks: desktopicon

[Registry]
; Same value the app's own "Start with Windows" switch uses.
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "{#AppName}"; ValueData: """{app}\{#AppExe}"" --tray"; Tasks: autostart; Flags: uninsdeletevalue
; Settings > Gaming > Captures: "Record what happened" off.
Root: HKCU; Subkey: "System\GameConfigStore"; ValueType: dword; ValueName: "GameDVR_Enabled"; ValueData: 0; Tasks: gamedvr
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\GameDVR"; ValueType: dword; ValueName: "AppCaptureEnabled"; ValueData: 0; Tasks: gamedvr
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\GameDVR"; ValueType: dword; ValueName: "HistoricalCaptureEnabled"; ValueData: 0; Tasks: gamedvr

[Run]
; Install, or update in place (keeps the widget's data). Runs when chosen, or when a widget is
; already there (it may have been added from Settings), so it never stays on an old version.
Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -Command ""Add-AppxPackage -Path '{app}\widget\GsrWidget.msix' -AllowUnsigned -ForceApplicationShutdown -ForceUpdateFromAnyVersion"""; StatusMsg: "Adding or updating the Game Bar widget..."; Flags: runhidden waituntilterminated; Check: ShouldInstallWidget
Filename: "{app}\{#AppExe}"; Description: "Start {#AppName} now"; Flags: postinstall nowait skipifsilent runasoriginaluser
; Silent self-update from the app (/VERYSILENT /RELAUNCH=1): start it again, quietly, in the tray.
Filename: "{app}\{#AppExe}"; Parameters: "--tray"; Flags: nowait runasoriginaluser; Check: ShouldRelaunch

[UninstallRun]
; Stop the widget first: Windows waits for a running app before removing its package.
Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -Command ""Stop-Process -Name GsrWidget -Force -ErrorAction SilentlyContinue; Get-AppxPackage -AllUsers GSR.GameBarWidget | ForEach-Object {{ Remove-AppxPackage -Package $_.PackageFullName -AllUsers }"""; Flags: runhidden waituntilterminated; RunOnceId: "RemoveWidget"

[Code]
const
  TrayClass = 'GSRWindowsTrayWindow';
  UninstallKey = 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{6F3C2B9A-4D1E-4E7B-9A55-2C8D1F0B7E42}_is1';
  PackagesKey = 'Software\Classes\Local Settings\Software\Microsoft\Windows\CurrentVersion\AppModel\Repository\Packages';
  WM_COMMAND_FROM_INSTANCE = $8002; { WM_APP + 2 in main.cpp }
  CMD_QUIT = 6;

var
  PreviousVersion: String; { '' = fresh install }

function IsWindows11: Boolean;
var
  V: TWindowsVersion;
begin
  GetWindowsVersionEx(V);
  { Unsigned app packages (the widget) install on Windows 11 only. }
  Result := V.Build >= 22000;
end;

{ Asks a running copy to quit the way "gsr-win.exe --quit" does, so it finishes
  any recording and lets go of its files. }
procedure QuitRunningApp;
var
  Wnd: HWND;
  I: Integer;
begin
  Wnd := FindWindowByClassName(TrayClass);
  if Wnd = 0 then
    Exit;
  PostMessage(Wnd, WM_COMMAND_FROM_INSTANCE, CMD_QUIT, 0);
  for I := 1 to 75 do
  begin
    Sleep(200);
    if FindWindowByClassName(TrayClass) = 0 then
      Break;
  end;
  Sleep(1500); { the window goes first; give the process a moment to exit }
end;

{ ---- Updates ---- }

function GetPreviousVersion: String;
begin
  Result := '';
  if not RegQueryStringValue(HKLM, UninstallKey, 'DisplayVersion', Result) then
    RegQueryStringValue(HKCU, UninstallKey, 'DisplayVersion', Result);
end;

{ Compares "0.10.2" and "0.2.0" number by number: -1, 0 or 1. }
function CompareVersions(A, B: String): Integer;
var
  PA, PB, NA, NB: Integer;
begin
  Result := 0;
  while (Result = 0) and ((A <> '') or (B <> '')) do
  begin
    PA := Pos('.', A); if PA = 0 then PA := Length(A) + 1;
    PB := Pos('.', B); if PB = 0 then PB := Length(B) + 1;
    NA := StrToIntDef(Copy(A, 1, PA - 1), 0);
    NB := StrToIntDef(Copy(B, 1, PB - 1), 0);
    Delete(A, 1, PA);
    Delete(B, 1, PB);
    if NA < NB then Result := -1
    else if NA > NB then Result := 1;
  end;
end;

function InitializeSetup: Boolean;
begin
  Result := True;
  PreviousVersion := GetPreviousVersion;
  if (PreviousVersion <> '') and (CompareVersions(PreviousVersion, '{#AppVersion}') > 0) and not WizardSilent then
    Result := MsgBox('A newer GPU Screen Recorder (' + PreviousVersion + ') is already installed.' + #13#10#13#10 +
                     'Install the older {#AppVersion} over it anyway?', mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES;
end;

procedure InitializeWizard;
begin
  if PreviousVersion = '' then
    Exit;
  if CompareVersions(PreviousVersion, '{#AppVersion}') = 0 then
    WizardForm.WelcomeLabel2.Caption := 'GPU Screen Recorder {#AppVersion} is already installed. Continuing reinstalls it, ' +
      'keeping your settings, videos and earlier choices.'
  else
    WizardForm.WelcomeLabel2.Caption := 'This will update GPU Screen Recorder from ' + PreviousVersion + ' to {#AppVersion}.' + #13#10#13#10 +
      'Your settings, videos and earlier choices are kept. The app closes for the update; you can start it again at the end.';
end;

{ The terms were accepted on the first install; don't ask again on updates. }
function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := (PageID = wpLicense) and (PreviousVersion <> '');
end;

{ ---- Game Bar widget ---- }

function WidgetInstalled: Boolean;
var
  Names: TArrayOfString;
  I: Integer;
begin
  Result := False;
  if RegGetSubkeyNames(HKCU, PackagesKey, Names) then
    for I := 0 to GetArrayLength(Names) - 1 do
      if Pos('GSR.GameBarWidget_', Names[I]) = 1 then
      begin
        Result := True;
        Exit;
      end;
end;

function ShouldRelaunch: Boolean;
begin
  Result := ExpandConstant('{param:RELAUNCH|0}') = '1';
end;

function ShouldInstallWidget: Boolean;
begin
  Result := IsWindows11 and (WizardIsTaskSelected('gamebar') or WidgetInstalled);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  QuitRunningApp;
  Result := '';
end;

function InitializeUninstall(): Boolean;
begin
  QuitRunningApp;
  Result := True;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep <> usPostUninstall then
    Exit;
  { Entries the app writes itself (gsrwin: links, Default apps registration, autostart). }
  RegDeleteKeyIncludingSubkeys(HKCU, 'Software\Classes\gsrwin');
  RegDeleteKeyIncludingSubkeys(HKCU, 'Software\Classes\GSRWindows.Link');
  RegDeleteKeyIncludingSubkeys(HKCU, 'Software\GSR-Windows');
  RegDeleteValue(HKCU, 'Software\RegisteredApplications', '{#AppName}');
  RegDeleteValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', '{#AppName}');

  if not UninstallSilent then
    if MsgBox('Also delete your GPU Screen Recorder settings and logs?' + #13#10#13#10 +
              'Your videos are not touched either way.', mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
      DelTree(ExpandConstant('{userappdata}\GSR-Windows'), True, True, True);
end;
