; SPDX-License-Identifier: GPL-3.0-only
#ifndef MyAppVersion
  #error Supply /DMyAppVersion=VERSION
#endif
#ifndef StageDirectory
  #error Supply /DStageDirectory=PATH
#endif

#define MyAppName "DSP ASIO Bridge"
#define MyAppPublisher "Yevgeniy Dundukov"

[Setup]
AppId={{3F833F45-E24E-4D63-B8D5-E7A0E0FAB087}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL=https://github.com/DonkeyHotNew/dsp-asio-bridge
DefaultDirName={autopf}\DspAsioBridge
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.22000
CloseApplications=yes
RestartApplications=no
Compression=lzma2
SolidCompression=yes
OutputBaseFilename=DspAsioBridge-{#MyAppVersion}-win-x64-setup
SetupIconFile=..\..\src\winui\DspAsioBridge.ico
UninstallDisplayIcon={app}\DspAsioBridge.exe
VersionInfoVersion={#MyAppVersion}.0
VersionInfoTextVersion={#MyAppVersion}
VersionInfoProductVersion={#MyAppVersion}.0
VersionInfoProductTextVersion={#MyAppVersion}
VersionInfoCompany={#MyAppPublisher}
VersionInfoCopyright=© 2026 Yevgeniy Dundukov
VersionInfoDescription={#MyAppName} Setup
VersionInfoProductName={#MyAppName}

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "ru"; MessagesFile: "compiler:Languages\Russian.isl"

[CustomMessages]
en.CloseInstalledBridge=Close the installed DSP ASIO Bridge and its ASIO control panel, then try again.
ru.CloseInstalledBridge=Закройте установленный DSP ASIO Bridge и панель драйвера ASIO, затем повторите попытку.

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#StageDirectory}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\DspAsioBridge.exe"; WorkingDir: "{app}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\DspAsioBridge.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\DspAsioBridge.exe"; Description: "{cm:LaunchProgram,{#MyAppName}}"; Flags: postinstall nowait skipifsilent

[Code]
const
  ProcessQueryLimitedInformation = $1000;
  SynchronizeAccess = $100000;
  WmClose = $0010;
  WaitObject0 = 0;

function GetWindowThreadProcessId(Window: HWND; var ProcessId: Cardinal): Cardinal;
  external 'GetWindowThreadProcessId@user32.dll stdcall';
function OpenProcess(DesiredAccess: Cardinal; InheritHandle: LongBool; ProcessId: Cardinal): THandle;
  external 'OpenProcess@kernel32.dll stdcall';
function QueryFullProcessImageName(Process: THandle; Flags: Cardinal; Image: String; var Size: Cardinal): LongBool;
  external 'QueryFullProcessImageNameW@kernel32.dll stdcall';
function WaitForSingleObject(Handle: THandle; Timeout: Cardinal): Cardinal;
  external 'WaitForSingleObject@kernel32.dll stdcall';
function CloseHandle(Handle: THandle): LongBool;
  external 'CloseHandle@kernel32.dll stdcall';

function CloseInstalledBridge: Boolean;
var
  Window: HWND;
  ProcessId, Size: Cardinal;
  Process: THandle;
  Image: String;
begin
  Result := True;
  Window := FindWindowByWindowName('{#MyAppName}');
  if (Window = 0) or (GetWindowThreadProcessId(Window, ProcessId) = 0) then
    Exit;

  Process := OpenProcess(ProcessQueryLimitedInformation or SynchronizeAccess, False, ProcessId);
  if Process = 0 then
    Exit;

  try
    Size := 32768;
    SetLength(Image, Size);
    if not QueryFullProcessImageName(Process, 0, Image, Size) then
      Exit;
    SetLength(Image, Size);
    { A portable copy can have the same title as the installed application. }
    if CompareText(Image, ExpandConstant('{app}\app\DspAsioBridge.exe')) <> 0 then
      Exit;

    Log('Requesting normal shutdown of the installed DSP ASIO Bridge.');
    if PostMessage(Window, WmClose, 0, 0) then
      Result := WaitForSingleObject(Process, 8000) = WaitObject0
    else
      Result := WaitForSingleObject(Process, 0) = WaitObject0;
  finally
    CloseHandle(Process);
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if not CloseInstalledBridge then
    Result := CustomMessage('CloseInstalledBridge');
end;

function InitializeUninstall: Boolean;
begin
  Result := CloseInstalledBridge;
  if not Result then
    SuppressibleMsgBox(CustomMessage('CloseInstalledBridge'), mbError, MB_OK, IDOK);
end;
