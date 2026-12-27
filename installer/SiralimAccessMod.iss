; Inno Setup script for the Siralim Ultimate Accessibility Mod.
; Built by the release workflow:  ISCC /DAppVersion=1.0 /DStageDir=..\stage installer\SiralimAccessMod.iss
; The installer copies the mod's two DLLs into the Siralim Ultimate game folder (found through
; Steam), and registers an uninstaller that removes exactly those files again.
; On every start it asks GitHub for the newest release, tells the user whether the mod needs
; updating, and asks before installing. If this installer itself is older than the newest release,
; it offers to download and run the newest installer instead.
; Command line: /NOUPDATECHECK skips the online check (silent installs never check).

#ifndef AppVersion
  #define AppVersion "dev"
#endif
#ifndef StageDir
  #define StageDir "..\stage"
#endif

[Setup]
AppId={{6B0C3E52-7A51-4C1B-9E0D-5B8F3D2A9C41}
AppName=Siralim Ultimate Accessibility Mod
AppVersion={#AppVersion}
AppVerName=Siralim Ultimate Accessibility Mod {#AppVersion}
AppPublisher=Destranis
AppPublisherURL=https://github.com/Destranis/siralim_access_revived
AppSupportURL=https://github.com/Destranis/siralim_access_revived/issues
AppUpdatesURL=https://github.com/Destranis/siralim_access_revived/releases/latest
DefaultDirName={code:GetGameDir}
AppendDefaultDirName=no
DirExistsWarning=no
UsePreviousAppDir=yes
DisableProgramGroupPage=yes
DisableReadyPage=no
UninstallFilesDir={app}\SiralimAccessMod
UninstallDisplayName=Siralim Ultimate Accessibility Mod
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir=..\out
OutputBaseFilename=SiralimAccessMod-Setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Messages]
SelectDirLabel3=Setup will install the accessibility mod into your Siralim Ultimate game folder. This is normally found automatically through Steam.
SelectDirBrowseLabel=To continue, click Next. If this is not your Siralim Ultimate folder (the one containing SiralimUltimate.exe), click Browse.
FinishedLabel=The accessibility mod is installed. Start your screen reader first, then launch Siralim Ultimate through Steam. You should hear "Siralim accessibility mod version {#AppVersion} loaded".

[Files]
Source: "{#StageDir}\version.dll";                 DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\prism.dll";                   DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\prism-LICENSES.txt";          DestDir: "{app}\SiralimAccessMod"; Flags: ignoreversion
Source: "{#StageDir}\README.txt";                  DestDir: "{app}\SiralimAccessMod"; Flags: ignoreversion

[InstallDelete]
; Speech libraries of mod versions before Prism.
Type: files; Name: "{app}\Tolk.dll"
Type: files; Name: "{app}\nvdaControllerClient64.dll"

[Run]
Filename: "{app}\SiralimAccessMod\README.txt"; Description: "Open the mod's README (hotkeys and help)"; Flags: postinstall shellexec skipifsilent unchecked

[Code]
const
  SteamAppKey = 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Steam App 1289810';
  ModUninstallKey = 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{6B0C3E52-7A51-4C1B-9E0D-5B8F3D2A9C41}_is1';
  LatestReleaseApi = 'https://api.github.com/repos/Destranis/siralim_access_revived/releases/latest';
  ReleaseDownloadBase = 'https://github.com/Destranis/siralim_access_revived/releases/download/';
  SetupAssetName = 'SiralimAccessMod-Setup.exe';
  ThisVersion = '{#AppVersion}';
  CRLF2 = #13#10#13#10;

// ---------- version helpers ----------

// Strips a leading "v" ("v1.2" -> "1.2").
function CleanVersion(V: String): String;
begin
  Result := Trim(V);
  if (Length(Result) > 0) and ((Result[1] = 'v') or (Result[1] = 'V')) then
    Delete(Result, 1, 1);
end;

// True when V looks like 1, 1.2, 1.2.3 ... (digits and dots only).
function IsNumericVersion(V: String): Boolean;
var
  I: Integer;
begin
  Result := Length(V) > 0;
  for I := 1 to Length(V) do
    if not (((V[I] >= '0') and (V[I] <= '9')) or (V[I] = '.')) then
    begin
      Result := False;
      Exit;
    end;
end;

// Takes the next dot-separated number off the front of V.
function NextVersionPart(var V: String): Integer;
var
  P: Integer;
  Part: String;
begin
  P := Pos('.', V);
  if P > 0 then
  begin
    Part := Copy(V, 1, P - 1);
    Delete(V, 1, P);
  end else
  begin
    Part := V;
    V := '';
  end;
  Result := StrToIntDef(Part, 0);
end;

// -1 if A < B, 0 if equal, 1 if A > B. "1.1" equals "1.1.0".
function CompareVersions(A, B: String): Integer;
var
  X, Y: Integer;
begin
  Result := 0;
  A := CleanVersion(A);
  B := CleanVersion(B);
  while (Result = 0) and ((A <> '') or (B <> '')) do
  begin
    X := NextVersionPart(A);
    Y := NextVersionPart(B);
    if X < Y then Result := -1
    else if X > Y then Result := 1;
  end;
end;

// ---------- online / installed lookups ----------

// Asks GitHub for the newest release tag. Returns '' when offline or on any error.
function GetLatestVersion: String;
var
  Http: Variant;
  Body: String;
  P: Integer;
begin
  Result := '';
  try
    Http := CreateOleObject('WinHttp.WinHttpRequest.5.1');
    Http.SetTimeouts(5000, 5000, 10000, 10000);
    Http.Open('GET', LatestReleaseApi, False);
    Http.SetRequestHeader('User-Agent', 'SiralimAccessMod-Setup');
    Http.SetRequestHeader('Accept', 'application/vnd.github+json');
    Http.Send('');
    if Http.Status <> 200 then Exit;
    Body := Http.ResponseText;
    P := Pos('"tag_name"', Body);
    if P = 0 then Exit;
    Delete(Body, 1, P + Length('"tag_name"') - 1);
    P := Pos('"', Body);            // opening quote of the value
    if P = 0 then Exit;
    Delete(Body, 1, P);
    P := Pos('"', Body);            // closing quote
    if P = 0 then Exit;
    Result := CleanVersion(Copy(Body, 1, P - 1));
    if not IsNumericVersion(Result) then Result := '';
  except
    Result := '';
  end;
end;

// The mod version currently installed (from this installer's own uninstall entry), or ''.
function GetInstalledVersion: String;
begin
  Result := '';
  if not RegQueryStringValue(HKLM64, ModUninstallKey, 'DisplayVersion', Result) then
    if not RegQueryStringValue(HKLM32, ModUninstallKey, 'DisplayVersion', Result) then
      Result := '';
end;

function DescribeInstalled(V: String): String;
begin
  if V = '' then
    Result := 'The mod is not installed yet.'
  else
    Result := 'Installed mod version: ' + V + '.';
end;

// Downloads the newest installer and starts it. True when it was started.
function DownloadAndRunLatest(Latest: String): Boolean;
var
  Url, FileName, Target: String;
  ResultCode: Integer;
begin
  Result := False;
  Url := ReleaseDownloadBase + 'v' + Latest + '/' + SetupAssetName;
  FileName := 'SiralimAccessMod-Setup-' + Latest + '.exe';
  try
    DownloadTemporaryFile(Url, FileName, '', nil);
  except
    MsgBox('The download of version ' + Latest + ' failed:' + #13#10 + GetExceptionMessage + CRLF2 +
      'You can download it yourself from github.com/Destranis/siralim_access_revived/releases.',
      mbError, MB_OK);
    Exit;
  end;
  // {tmp} is deleted when this installer closes, so move the new one to the Windows temp folder.
  Target := AddBackslash(GetTempDir) + FileName;
  if not FileCopy(ExpandConstant('{tmp}\') + FileName, Target, False) then
  begin
    MsgBox('Could not save the downloaded installer to ' + Target + '.', mbError, MB_OK);
    Exit;
  end;
  // /NOUPDATECHECK: the downloaded installer is already the newest, no need to check again.
  Result := ShellExec('open', Target, '/NOUPDATECHECK', '', SW_SHOWNORMAL, ewNoWait, ResultCode);
  if not Result then
    MsgBox('Could not start the downloaded installer: ' + SysErrorMessage(ResultCode), mbError, MB_OK);
end;

// Runs before the wizard opens. Returning False closes this installer.
function InitializeSetup: Boolean;
var
  Latest, Installed, Msg: String;
begin
  Result := True;
  if WizardSilent or (ExpandConstant('{param:NOUPDATECHECK|}') <> '') then Exit;
  if CompareText(ThisVersion, 'dev') = 0 then Exit;   // local test builds have no version

  Installed := GetInstalledVersion;
  Latest := GetLatestVersion;

  // ---- A newer release than this installer exists: offer to fetch it. ----
  if (Latest <> '') and (CompareVersions(Latest, ThisVersion) > 0) then
  begin
    if (Installed <> '') and (CompareVersions(Installed, Latest) >= 0) then
      Msg := 'Your mod is up to date. ' + DescribeInstalled(Installed) + CRLF2 +
        'This installer is an older version (' + ThisVersion + ') and is not needed.' + CRLF2 +
        'Download and reinstall the newest version ' + Latest + ' anyway?'
    else
      Msg := 'An update is available. The newest mod version is ' + Latest + '.' + #13#10 +
        DescribeInstalled(Installed) + #13#10 +
        'This installer contains the older version ' + ThisVersion + '.' + CRLF2 +
        'Download and install version ' + Latest + ' now?' + CRLF2 +
        'Yes downloads and starts the newest installer. No continues with version ' + ThisVersion + '.';
    if MsgBox(Msg, mbConfirmation, MB_YESNO) = IDYES then
    begin
      if DownloadAndRunLatest(Latest) then
      begin
        Result := False;   // the new installer takes over
        Exit;
      end;
      // Download failed: fall through and offer this installer's version.
    end else if (Installed <> '') and (CompareVersions(Installed, Latest) >= 0) then
    begin
      Result := False;     // already up to date and user declined
      Exit;
    end;
  end;

  // ---- This installer is the newest (or the check failed, or the user chose to continue). ----
  if Installed = '' then
    Msg := 'The accessibility mod is not installed yet.' + CRLF2 +
      'Install version ' + ThisVersion + ' now?'
  else if CompareVersions(Installed, ThisVersion) < 0 then
    Msg := 'An update is available. ' + DescribeInstalled(Installed) + #13#10 +
      'This installer contains version ' + ThisVersion + '.' + CRLF2 +
      'Update to version ' + ThisVersion + ' now?'
  else if CompareVersions(Installed, ThisVersion) = 0 then
    Msg := 'Your mod is up to date. ' + DescribeInstalled(Installed) + CRLF2 +
      'You do not need to update. Reinstall version ' + ThisVersion + ' anyway?'
  else
    Msg := 'You already have a newer mod version installed. ' + DescribeInstalled(Installed) + #13#10 +
      'This installer contains the older version ' + ThisVersion + '.' + CRLF2 +
      'Install the older version ' + ThisVersion + ' anyway?';
  if Latest = '' then
    Msg := Msg + CRLF2 + '(Could not check online for a newer version.)';
  Result := MsgBox(Msg, mbConfirmation, MB_YESNO) = IDYES;
end;

function GetGameDir(Param: String): String;
var
  Path: String;
begin
  Result := '';
  // Steam records the game's install folder in its uninstall entry (app id 1289810).
  if RegQueryStringValue(HKLM64, SteamAppKey, 'InstallLocation', Path) and DirExists(Path) then
    Result := Path
  else if RegQueryStringValue(HKLM32, SteamAppKey, 'InstallLocation', Path) and DirExists(Path) then
    Result := Path
  // Otherwise: the default Steam library.
  else if RegQueryStringValue(HKLM32, 'SOFTWARE\Valve\Steam', 'InstallPath', Path) and
          DirExists(AddBackslash(Path) + 'steamapps\common\Siralim Ultimate') then
    Result := AddBackslash(Path) + 'steamapps\common\Siralim Ultimate'
  else if RegQueryStringValue(HKCU, 'SOFTWARE\Valve\Steam', 'SteamPath', Path) and
          DirExists(AddBackslash(Path) + 'steamapps\common\Siralim Ultimate') then
    Result := AddBackslash(Path) + 'steamapps\common\Siralim Ultimate'
  else
    Result := ExpandConstant('{commonpf32}\Steam\steamapps\common\Siralim Ultimate');
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if CurPageID = wpSelectDir then
  begin
    if not FileExists(AddBackslash(WizardDirValue) + 'SiralimUltimate.exe') then
      Result := MsgBox('SiralimUltimate.exe was not found in this folder:' + #13#10 + WizardDirValue + #13#10#13#10 +
        'The mod only works when installed into the Siralim Ultimate game folder. Install here anyway?',
        mbConfirmation, MB_YESNO) = IDYES;
  end;
end;
