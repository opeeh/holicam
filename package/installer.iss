; HolicCam installer for OBS Studio 33 (Windows x64), built with Inno Setup 6.
; Built by package/build-package.ps1, which passes:
;   /DAppVersion=<x.y.z[-beta.n]> /DFileVersion=<x.y.z> /DStageDir=<plugin folder> /DRepoDir=<repository> /DOutputDir=<output>
; Installs into the OBS plugin layout: C:\ProgramData\obs-studio\plugins\holiccam\{bin\64bit,data}.
; Portable OBS is not supported by the installer; use the zip archive for it.

#ifndef AppVersion
  #error AppVersion is not defined
#endif

#define AppName "HolicCam"
#define AppPublisher "Opeh"
#define AppURL "https://github.com/opeeh/holiccam"

[Setup]
; Never reuse this AppId for another program; upgrades are matched by it.
AppId={{6C1F3B9E-52A4-4E7D-9B0C-2E7A41D8C5F3}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppPublisher}
AppPublisherURL={#AppURL}
AppSupportURL={#AppURL}/issues
AppUpdatesURL={#AppURL}/releases
AppCopyright=Copyright (C) 2026 Opeh
VersionInfoVersion={#FileVersion}
VersionInfoProductName={#AppName}
VersionInfoDescription={#AppName} Setup
VersionInfoCompany={#AppPublisher}

ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; ProgramData is writable without administrator rights, so the installer does not ask for them.
PrivilegesRequired=lowest
DefaultDirName={commonappdata}\obs-studio\plugins\holiccam
DisableDirPage=yes
DisableProgramGroupPage=yes
DisableReadyPage=no
UsePreviousAppDir=no
DirExistsWarning=no
Uninstallable=yes
UninstallDisplayName={#AppName} (OBS Studio plugin)
CloseApplications=yes
RestartApplications=no

WizardStyle=modern
LicenseFile={#RepoDir}\LICENSE
OutputDir={#OutputDir}
OutputBaseFilename=holiccam-{#AppVersion}-windows-x64-obs33-setup
Compression=lzma2/ultra64
SolidCompression=yes
ShowLanguageDialog=auto

[Languages]
Name: "polish"; MessagesFile: "compiler:Languages\Polish.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[CustomMessages]
polish.NoObs=Nie znaleziono OBS Studio na tym komputerze. HolicCam to wtyczka do OBS Studio 33.%n%nZainstalować mimo to?
english.NoObs=OBS Studio was not found on this computer. HolicCam is a plugin for OBS Studio 33.%n%nInstall anyway?
polish.ObsRunning=OBS Studio jest uruchomiony. Zamknij OBS i kliknij OK.
english.ObsRunning=OBS Studio is running. Close OBS, then click OK to continue.
polish.ObsStillRunning=OBS Studio nadal działa. Zamknij go i uruchom instalator ponownie.
english.ObsStillRunning=OBS Studio is still running. Close it and run the installer again.

[Messages]
polish.FinishedLabel=HolicCam jest zainstalowany.%n%nUruchom OBS, kliknij prawym przyciskiem źródło kamery → Filtry → + → „HolicCam: ustawienia kamery”. Potem kliknij „Kreator: ustaw kamerę automatycznie”.
english.FinishedLabel=HolicCam is installed.%n%nStart OBS, right-click your camera source -> Filters -> + -> "HolicCam: Camera Settings". Then click "Wizard: set up the camera automatically".

[InstallDelete]
; Remove the files of a previous version first, so no stale files stay behind.
Type: filesandordirs; Name: "{app}\bin"
Type: filesandordirs; Name: "{app}\data"

[Files]
Source: "{#StageDir}\bin\64bit\holiccam.dll"; DestDir: "{app}\bin\64bit"; Flags: ignoreversion
Source: "{#StageDir}\data\*"; DestDir: "{app}\data"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#RepoDir}\LICENSE"; DestDir: "{app}"; Flags: ignoreversion

[UninstallDelete]
Type: dirifempty; Name: "{app}"

[Code]
function IsObsRunning(): Boolean;
var
  ResultCode: Integer;
begin
  // find.exe returns 0 when obs64.exe is in the task list
  Result := Exec(ExpandConstant('{cmd}'), '/C tasklist /FI "IMAGENAME eq obs64.exe" /NH | find /I "obs64.exe" >NUL',
    '', SW_HIDE, ewWaitUntilTerminated, ResultCode) and (ResultCode = 0);
end;

function IsObsInstalled(): Boolean;
var
  Path: String;
begin
  Result := RegQueryStringValue(HKLM64, 'SOFTWARE\OBS Studio', '', Path)
    or RegQueryStringValue(HKCU, 'SOFTWARE\OBS Studio', '', Path)
    or FileExists(ExpandConstant('{commonpf64}\obs-studio\bin\64bit\obs64.exe'));
end;

function InitializeSetup(): Boolean;
begin
  Result := True;
  if (not WizardSilent()) and (not IsObsInstalled()) then
    Result := MsgBox(CustomMessage('NoObs'), mbConfirmation, MB_YESNO) = IDYES;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  while IsObsRunning() do begin
    if WizardSilent() then begin
      Result := CustomMessage('ObsStillRunning');
      exit;
    end;
    if MsgBox(CustomMessage('ObsRunning'), mbInformation, MB_OKCANCEL) = IDCANCEL then begin
      Result := CustomMessage('ObsStillRunning');
      exit;
    end;
  end;
end;

function InitializeUninstall(): Boolean;
begin
  Result := True;
  while IsObsRunning() do begin
    if UninstallSilent() then begin
      Result := False;
      exit;
    end;
    if MsgBox(CustomMessage('ObsRunning'), mbInformation, MB_OKCANCEL) = IDCANCEL then begin
      Result := False;
      exit;
    end;
  end;
end;
