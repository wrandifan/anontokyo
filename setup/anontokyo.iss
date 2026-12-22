; Builds the anontokyo installer.
;   ISCC /DAppVersion=0.1.0 /DStageDir=C:\path\to\anontokyo-0.1.0 setup\anontokyo.iss
; StageDir is the release folder (anontokyo.exe, hato\, mkvtoolnix\, data\theme, data\db, ...).
#ifndef AppVersion
  #define AppVersion "0.1.0"
#endif
#ifndef StageDir
  #error Pass /DStageDir=<release folder>
#endif

[Setup]
AppId={{B6B3C1D2-5E1A-4F7B-9C55-A07107A0C0DE}
AppName=anontokyo
AppVersion={#AppVersion}
AppPublisher=anontokyo contributors
AppPublisherURL=https://github.com/wrandifan/anontokyo
DefaultDirName={autopf}\anontokyo
DefaultGroupName=anontokyo
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputBaseFilename=anontokyo-{#AppVersion}-setup
OutputDir=.
Compression=lzma2
SolidCompression=yes
LicenseFile={#StageDir}\LICENSE.txt
UninstallDisplayIcon={app}\anontokyo.exe
WizardStyle=modern
DisableProgramGroupPage=yes

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; Flags: unchecked

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs ignoreversion
; Tells the program to keep your data in %AppData%\anontokyo
Source: "installed.txt"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\anontokyo"; Filename: "{app}\anontokyo.exe"
Name: "{group}\Uninstall anontokyo"; Filename: "{uninstallexe}"
Name: "{autodesktop}\anontokyo"; Filename: "{app}\anontokyo.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\anontokyo.exe"; Description: "Start anontokyo"; Flags: nowait postinstall skipifsilent

[Code]
// Your settings, AniList sign-in and caches stay unless you say otherwise.
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then
    if MsgBox('Also delete your anontokyo data (settings, AniList sign-in, caches) in ' + ExpandConstant('{userappdata}\anontokyo') + '?',
              mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
      DelTree(ExpandConstant('{userappdata}\anontokyo'), True, True, True);
end;
