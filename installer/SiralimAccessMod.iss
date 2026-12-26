; Inno Setup script for the Siralim Ultimate Accessibility Mod.
; Built by the release workflow:  ISCC /DAppVersion=1.0 /DStageDir=..\stage installer\SiralimAccessMod.iss
; The installer copies the mod's three DLLs into the Siralim Ultimate game folder (found through
; Steam), and registers an uninstaller that removes exactly those files again.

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
FinishedLabel=The accessibility mod is installed. Start NVDA first, then launch Siralim Ultimate through Steam. You should hear "Siralim accessibility mod version {#AppVersion} loaded".

[Files]
Source: "{#StageDir}\version.dll";                 DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\Tolk.dll";                    DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\nvdaControllerClient64.dll";  DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\README.txt";                  DestDir: "{app}\SiralimAccessMod"; Flags: ignoreversion

[Run]
Filename: "{app}\SiralimAccessMod\README.txt"; Description: "Open the mod's README (hotkeys and help)"; Flags: postinstall shellexec skipifsilent unchecked

[Code]
const
  SteamAppKey = 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Steam App 1289810';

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
