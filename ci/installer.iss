; MyOBS installer (Inno Setup 6). Built by ci/build-installer.ps1 from the assembled runtime/ folder:
;   ISCC /DMyAppVersion=0.1.0 /DSourceDir=...\runtime /DOutDir=... /DRedist=...\vc_redist.x64.exe
;        /DVCMajor=14 /DVCMinor=44 /DVCBld=35211 installer.iss
; Program Files\MyOBS, Start menu shortcut, optional desktop shortcut, uninstaller,
; Microsoft Visual C++ 2015-2022 x64 runtime installed when missing or older, *.myobs opens in MyOBS.

#ifndef MyAppVersion
  #define MyAppVersion "0.1.0"
#endif
#ifndef SourceDir
  #define SourceDir "..\runtime"
#endif
#ifndef OutDir
  #define OutDir "..\installer"
#endif
#ifndef Redist
  #define Redist "vc_redist.x64.exe"
#endif
#ifndef VCMajor
  #define VCMajor "14"
#endif
#ifndef VCMinor
  #define VCMinor "0"
#endif
#ifndef VCBld
  #define VCBld "0"
#endif
#define MyAppExe "bin\64bit\myobs.exe"

[Setup]
AppId={{6F3C2A51-9B0E-4C1D-8E57-2B7A4D9C1F38}
AppName=MyOBS
AppVersion={#MyAppVersion}
AppVerName=MyOBS {#MyAppVersion}
AppPublisher=MyOBS
AppPublisherURL=https://github.com/ushtozhish/myobs
AppSupportURL=https://github.com/ushtozhish/myobs
DefaultDirName={autopf}\MyOBS
DefaultGroupName=MyOBS
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
OutputDir={#OutDir}
OutputBaseFilename=MyOBS-Setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
ChangesAssociations=yes
CloseApplications=yes
UninstallDisplayIcon={app}\{#MyAppExe}
UninstallDisplayName=MyOBS {#MyAppVersion}
VersionInfoVersion={#MyAppVersion}

[Languages]
Name: "russian"; MessagesFile: "compiler:Languages\Russian.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[InstallDelete]
; files of the previous version that are gone from the new one (plugins, Qt) must not stay
Type: filesandordirs; Name: "{app}\bin"
Type: filesandordirs; Name: "{app}\data"
Type: filesandordirs; Name: "{app}\obs-plugins"

[Files]
Source: "{#SourceDir}\*"; DestDir: "{app}"; Excludes: "*.pdb,*.ilk,myobs-tests.exe,myobs-drift-test.exe,myobs-control-test.exe,myobs-call-test.exe"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#Redist}"; DestDir: "{tmp}"; DestName: "vc_redist.x64.exe"; Flags: deleteafterinstall

[Icons]
Name: "{group}\MyOBS"; Filename: "{app}\{#MyAppExe}"; WorkingDir: "{app}\bin\64bit"
Name: "{group}\{cm:UninstallProgram,MyOBS}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\MyOBS"; Filename: "{app}\{#MyAppExe}"; WorkingDir: "{app}\bin\64bit"; Tasks: desktopicon

[Registry]
Root: HKA; Subkey: "Software\Classes\.myobs"; ValueType: string; ValueName: ""; ValueData: "MyOBS.Project"; Flags: uninsdeletevalue
Root: HKA; Subkey: "Software\Classes\.myobs\OpenWithProgids"; ValueType: string; ValueName: "MyOBS.Project"; ValueData: ""; Flags: uninsdeletevalue
Root: HKA; Subkey: "Software\Classes\MyOBS.Project"; ValueType: string; ValueName: ""; ValueData: "Проект MyOBS"; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\Classes\MyOBS.Project\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\{#MyAppExe},0"
Root: HKA; Subkey: "Software\Classes\MyOBS.Project\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#MyAppExe}"" ""%1"""
Root: HKA; Subkey: "Software\Classes\Applications\myobs.exe\SupportedTypes"; ValueType: string; ValueName: ".myobs"; ValueData: ""; Flags: uninsdeletekey

[Run]
Filename: "{tmp}\vc_redist.x64.exe"; Parameters: "/install /quiet /norestart"; StatusMsg: "Установка Microsoft Visual C++ Runtime…"; Check: VCRedistNeeded; Flags: waituntilterminated
Filename: "{app}\{#MyAppExe}"; Description: "{cm:LaunchProgram,MyOBS}"; WorkingDir: "{app}\bin\64bit"; Flags: nowait postinstall skipifsilent

[Code]
const
  RuntimeKey = 'SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64';

function RuntimeVersion(Root: Integer; var Major, Minor, Bld: Cardinal): Boolean;
var
  Installed: Cardinal;
begin
  Result := RegQueryDWordValue(Root, RuntimeKey, 'Installed', Installed) and (Installed = 1) and
    RegQueryDWordValue(Root, RuntimeKey, 'Major', Major) and
    RegQueryDWordValue(Root, RuntimeKey, 'Minor', Minor) and
    RegQueryDWordValue(Root, RuntimeKey, 'Bld', Bld);
end;

{ the bundled runtime is installed when none is there or the installed one is older }
function VCRedistNeeded: Boolean;
var
  Major, Minor, Bld: Cardinal;
begin
  Result := True;
  if RuntimeVersion(HKLM32, Major, Minor, Bld) or RuntimeVersion(HKLM64, Major, Minor, Bld) then
    Result := (Major < {#VCMajor}) or ((Major = {#VCMajor}) and ((Minor < {#VCMinor}) or
      ((Minor = {#VCMinor}) and (Bld < {#VCBld}))));
end;
