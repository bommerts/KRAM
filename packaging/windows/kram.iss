; ============================================================================
; KRAM Archiver — Windows x64 Installer Script (Inno Setup 6)
; Builds: dist\KRAM-Setup-1.0.0-x64.exe
; Supports per-user zero-UAC install, Windows 11 + Classic Explorer menus,
; .kram/.krm file associations, PATH registration, and silent auto-updates.
; ============================================================================

#define MyAppName      "KRAM Archiver"
#define MyAppVersion   "1.0.0"
#define MyAppPublisher "KRAM"
#define MyAppURL       "https://github.com/bommerts/KRAM"
#define MyAppExeName   "kramgui.exe"

[Setup]
AppId={{B7D54E1A-9F3C-4B28-8C6E-2D9F4A1E6B72}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}
AppUpdatesURL={#MyAppURL}/releases
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
AllowNoIcons=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir=..\..\dist
OutputBaseFilename=KRAM-Setup-{#MyAppVersion}-x64
SetupIconFile=..\..\csrc\gui\kram.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
UninstallDisplayName={#MyAppName}
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes
RestartApplications=no
ChangesEnvironment=yes
ChangesAssociations=yes
DisableProgramGroupPage=auto

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "shellmenu";   Description: "Install Windows Explorer right-click context menus && .kram/.krm file associations"; GroupDescription: "Windows Integration:"
Name: "addpath";     Description: "Add KRAM CLI (kram.exe) to PATH"; GroupDescription: "Windows Integration:"
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "..\..\kram.exe";                       DestDir: "{app}";           Flags: ignoreversion
Source: "..\..\kramgui.exe";                    DestDir: "{app}";           Flags: ignoreversion
Source: "..\..\KramShellExt.dll";               DestDir: "{app}";           Flags: ignoreversion restartreplace
Source: "..\..\shell_pkg\AppxManifest.xml";     DestDir: "{app}\shell_pkg"; Flags: ignoreversion
Source: "..\..\shell_pkg\Square150x150Logo.png"; DestDir: "{app}\shell_pkg"; Flags: ignoreversion
Source: "..\..\shell_pkg\Square44x44Logo.png";  DestDir: "{app}\shell_pkg"; Flags: ignoreversion
Source: "..\..\shell_pkg\StoreLogo.png";        DestDir: "{app}\shell_pkg"; Flags: ignoreversion
Source: "..\..\README.md";                      DestDir: "{app}";           Flags: ignoreversion

[Icons]
Name: "{group}\{#MyAppName}";                Filename: "{app}\{#MyAppExeName}"
Name: "{group}\{cm:UninstallProgram,{#MyAppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}";          Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Parameters: "--register-shell --silent"; Tasks: shellmenu; Flags: runhidden waituntilterminated; StatusMsg: "Registering Windows Explorer context menus..."
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(MyAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent
Filename: "{app}\{#MyAppExeName}"; Check: IsSilentUpdate; Flags: nowait

[UninstallRun]
Filename: "{app}\{#MyAppExeName}"; Parameters: "--unregister-shell --silent"; Flags: runhidden waituntilterminated; RunOnceId: "KramUnregShell"

[Code]
function IsSilentUpdate: Boolean;
begin
  Result := (ExpandConstant('{param:KRAMUPDATE|0}') = '1');
end;

function EnvRootKey: Integer;
begin
  if IsAdminInstallMode then
    Result := HKEY_LOCAL_MACHINE
  else
    Result := HKEY_CURRENT_USER;
end;

function EnvSubKey: String;
begin
  if IsAdminInstallMode then
    Result := 'SYSTEM\CurrentControlSet\Control\Session Manager\Environment'
  else
    Result := 'Environment';
end;

procedure AddAppToPath(const Dir: String);
var
  OldPath, CheckPath, CheckDir, NewPath: String;
begin
  if not RegQueryStringValue(EnvRootKey, EnvSubKey, 'Path', OldPath) then
    OldPath := '';
  CheckPath := ';' + Uppercase(OldPath) + ';';
  CheckDir := ';' + Uppercase(Dir) + ';';
  if Pos(CheckDir, CheckPath) > 0 then
    Exit;
  if (Length(OldPath) > 0) and (OldPath[Length(OldPath)] <> ';') then
    NewPath := OldPath + ';' + Dir
  else
    NewPath := OldPath + Dir;
  RegWriteExpandStringValue(EnvRootKey, EnvSubKey, 'Path', NewPath);
end;

procedure RemoveAppFromPath(const Dir: String);
var
  OldPath, UpperOld, UpperDir, NewPath: String;
  P: Integer;
begin
  if not RegQueryStringValue(EnvRootKey, EnvSubKey, 'Path', OldPath) then
    Exit;
  NewPath := OldPath;
  UpperDir := Uppercase(Dir);
  while True do
  begin
    UpperOld := Uppercase(NewPath);
    P := Pos(';' + UpperDir + ';', ';' + UpperOld + ';');
    if P = 0 then
      Break;
    if P = 1 then
    begin
      Delete(NewPath, 1, Length(Dir));
      if (Length(NewPath) > 0) and (NewPath[1] = ';') then
        Delete(NewPath, 1, 1);
    end
    else
    begin
      Delete(NewPath, P - 1, Length(Dir) + 1);
    end;
  end;
  if NewPath <> OldPath then
    RegWriteExpandStringValue(EnvRootKey, EnvSubKey, 'Path', NewPath);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('addpath') then
    AddAppToPath(ExpandConstant('{app}'));
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then
    RemoveAppFromPath(ExpandConstant('{app}'));
end;
