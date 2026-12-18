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
en.WaitForAudioHost=Cannot access EqualizerAPOHost.exe for replacement. Check whether the file is in use and try again.
ru.WaitForAudioHost=Не удалось получить доступ к EqualizerAPOHost.exe для замены. Проверьте, свободен ли файл, и повторите попытку.

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#StageDirectory}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Registry]
Root: HKCU; Subkey: "Software\DspAsioBridge\Tray"; ValueType: string; ValueName: "{app}\app\DspAsioBridge.exe"; ValueData: "{code:TrayGuid}"; Flags: uninsdeletevalue uninsdeletekeyifempty

Root: HKCU; Subkey: "Software\DspAsioBridge\PendingTray"; ValueType: string; ValueName: "{app}\app\DspAsioBridge.exe"; ValueData: "{code:LegacyTrayId}"; Check: HasLegacyTray; Flags: uninsdeletevalue uninsdeletekeyifempty

[Icons]
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\DspAsioBridge.exe"; WorkingDir: "{app}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\DspAsioBridge.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\DspAsioBridge.exe"; Description: "{cm:LaunchProgram,{#MyAppName}}"; Flags: postinstall nowait skipifsilent

[Code]
const
  TrayHistory = 'Control Panel\NotifyIconSettings';
  ProcessQueryLimitedInformation = $1000;
  SynchronizeAccess = $100000;
  WmClose = $0010;
  BridgeExitMarker = $42524558; { tray_icon.cpp: explicit shutdown, not hide-to-tray }
  WaitObject0 = 0;
  HostRetryIntervalMs = 100;
  HostMaxRetries = 80;

var
  InstalledTrayGuid: String;

function CoCreateGuid(var Guid: TGUID): Integer;
  external 'CoCreateGuid@ole32.dll stdcall';
function StringFromGUID2(var Guid: TGUID; Text: String; Count: Integer): Integer;
  external 'StringFromGUID2@ole32.dll stdcall';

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

{ Recognize the path-based identifier used by the first GUID installer. }
function PreviousPathGuid: String;
var
  Digest: String;
begin
  Digest := GetSHA256OfUnicodeString('DspAsioBridge.Tray.v1|' +
    Lowercase(ExpandConstant('{app}\app\DspAsioBridge.exe')));
  Result := '{' + Copy(Digest, 1, 8) + '-' + Copy(Digest, 9, 4) +
    '-8' + Copy(Digest, 14, 3) + '-a' + Copy(Digest, 18, 3) +
    '-' + Copy(Digest, 21, 12) + '}';
end;

{ Explorer can retain a deleted identity in memory until sign-out. Reuse it only
  for in-place upgrades, not after a complete uninstall. }
function TrayGuid(Param: String): String;
var
  Image, Key, Previous, Path, Candidate: String;
  Id: TGUID;
  Names: TArrayOfString;
  I: Integer;
begin
  Image := ExpandConstant('{app}\app\DspAsioBridge.exe');
  if InstalledTrayGuid = '' then
    RegQueryStringValue(HKCU, 'Software\DspAsioBridge\Tray', Image, InstalledTrayGuid);
  if (InstalledTrayGuid = '') and not IsUninstaller then begin
    Previous := PreviousPathGuid;
    if RegGetSubkeyNames(HKCU, TrayHistory, Names) then
      for I := 0 to GetArrayLength(Names) - 1 do begin
        Key := TrayHistory + '\' + Names[I];
        if RegQueryStringValue(HKCU, Key, 'ExecutablePath', Path) and
           (CompareText(Path, Image) = 0) and
           RegQueryStringValue(HKCU, Key, 'IconGuid', Candidate) and
           (CompareText(Candidate, Previous) = 0) then
          InstalledTrayGuid := Previous;
      end;
    if InstalledTrayGuid = '' then begin
      SetLength(InstalledTrayGuid, 39);
      if (CoCreateGuid(Id) <> 0) or (StringFromGUID2(Id, InstalledTrayGuid, 39) <> 39) then
        RaiseException('Cannot create notification icon GUID');
      SetLength(InstalledTrayGuid, 38);
    end;
  end;
  Result := InstalledTrayGuid;
end;

{ Only the installed WinUI executable and its two known identities qualify. }
function TrayRecordKind(Id: String): Integer;
var
  I: Integer;
  Key, Image, Guid: String;
  Uid: Cardinal;
begin
  Result := 0;
  if (Length(Id) = 0) or (Length(Id) > 20) then Exit;
  for I := 1 to Length(Id) do
    if (Id[I] < '0') or (Id[I] > '9') then Exit;
  Key := TrayHistory + '\' + Id;
  if not RegQueryStringValue(HKCU, Key, 'ExecutablePath', Image) then Exit;
  if CompareText(Image, ExpandConstant('{app}\app\DspAsioBridge.exe')) <> 0 then Exit;
  if RegValueExists(HKCU, Key, 'IconGuid') then begin
    if RegQueryStringValue(HKCU, Key, 'IconGuid', Guid) then
      if (Guid <> '') and (CompareText(Guid, TrayGuid('')) = 0) then Result := 2;
  end else if RegQueryDWordValue(HKCU, Key, 'UID', Uid) then
    if Uid = 1 then Result := 1;
end;

function LegacyTrayId(Param: String): String;
var
  Names: TArrayOfString;
  I: Integer;
begin
  Result := '';
  if not RegGetSubkeyNames(HKCU, TrayHistory, Names) then Exit;
  for I := 0 to GetArrayLength(Names) - 1 do
    if TrayRecordKind(Names[I]) = 1 then begin
      if Result <> '' then begin
        Result := '';
        Exit;
      end;
      Result := Names[I];
    end;
end;

function HasLegacyTray: Boolean;
begin
  Result := LegacyTrayId('') <> '';
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
var
  Names, Children: TArrayOfString;
  I: Integer;
  Key: String;
begin
  if Step = usUninstall then InstalledTrayGuid := TrayGuid('');
  if Step <> usPostUninstall then Exit;
  if FileExists(ExpandConstant('{app}\app\DspAsioBridge.exe')) then Exit;
  if not RegGetSubkeyNames(HKCU, TrayHistory, Names) then Exit;
  for I := 0 to GetArrayLength(Names) - 1 do begin
    Key := TrayHistory + '\' + Names[I];
    if TrayRecordKind(Names[I]) <> 0 then
      if RegGetSubkeyNames(HKCU, Key, Children) then
        if GetArrayLength(Children) = 0 then
          if not RegDeleteKeyIncludingSubkeys(HKCU, Key) then
            Log('Could not remove the installed tray record.');
  end;
end;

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
    if PostMessage(Window, WmClose, BridgeExitMarker, 0) then
      Result := WaitForSingleObject(Process, 8000) = WaitObject0
    else
      Result := WaitForSingleObject(Process, 0) = WaitObject0;
  finally
    CloseHandle(Process);
  end;
end;

{ XT может удерживать свои файлы после выхода WinUI и ASIO-хоста (linger=2500).
  Проверяем только EXE данной установки, без записи и завершения процессов. }
function PrepareBridgeFiles: String;
var
  HostPath: String;
  Probe: TFileStream;
  Attempt: Integer;
begin
  Result := '';
  if not CloseInstalledBridge then begin
    Result := CustomMessage('CloseInstalledBridge');
    Exit;
  end;

  HostPath := ExpandConstant('{app}\app\EqualizerAPOHost.exe');
  for Attempt := 0 to HostMaxRetries do begin
    if not FileExists(HostPath) then Exit;
    try
      Probe := TFileStream.Create(HostPath, fmOpenWrite or fmShareDenyNone);
      Probe.Free;
      if Attempt > 0 then Log('Installed audio processor executable is available.');
      Exit;
    except
      if Attempt = 0 then Log('Waiting for the installed audio processor to release its executable.');
      if Attempt = HostMaxRetries then Log(GetExceptionMessage);
    end;
    if Attempt < HostMaxRetries then Sleep(HostRetryIntervalMs);
  end;
  Log('Cannot open the installed audio processor executable for replacement.');
  Result := CustomMessage('WaitForAudioHost');
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := PrepareBridgeFiles;
end;

function InitializeUninstall: Boolean;
var
  Problem: String;
begin
  Problem := PrepareBridgeFiles;
  Result := Problem = '';
  if not Result then
    SuppressibleMsgBox(Problem, mbError, MB_OK, IDOK);
end;
