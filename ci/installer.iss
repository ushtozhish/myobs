; MyOBS installer (Inno Setup 6). Built by ci/build-installer.ps1 from the assembled runtime/ folder:
;   ISCC /DMyAppVersion=0.1.0 /DSourceDir=...\runtime /DOutDir=... /DRedist=...\vc_redist.x64.exe
;        /DVCMajor=14 /DVCMinor=44 /DVCBld=35211 installer.iss
; Program Files\MyOBS, Start menu shortcut, optional desktop shortcut, uninstaller,
; Microsoft Visual C++ 2015-2022 x64 runtime installed when missing or older, *.myobs opens in MyOBS.
; Languages: English (default), Russian, Kazakh (ci/Kazakh.isl, unofficial, over Default.isl). A first
; install also gives MyOBS the installer's language (Settings → Interface changes it later).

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
#define EncoderExe "bin\64bit\myobs-encoder.exe"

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
UninstallDisplayIcon={app}\{#MyAppExe},0
; the program's icon (app/icons/myobs.svg) on the installer and the uninstaller too
SetupIconFile=..\app\icons\myobs.ico
UninstallDisplayName=MyOBS {#MyAppVersion}
VersionInfoVersion={#MyAppVersion}

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "russian"; MessagesFile: "compiler:Languages\Russian.isl"
Name: "kazakh"; MessagesFile: "compiler:Default.isl,Kazakh.isl"

[CustomMessages]
english.ProjectFileType=MyOBS project
russian.ProjectFileType=Проект MyOBS
kazakh.ProjectFileType=MyOBS жобасы
english.InstallingVCRedist=Installing Microsoft Visual C++ Runtime…
russian.InstallingVCRedist=Установка Microsoft Visual C++ Runtime…
kazakh.InstallingVCRedist=Microsoft Visual C++ Runtime орнатылуда…
english.RegisteringCamera=Registering the virtual camera «MyOBS Camera»…
russian.RegisteringCamera=Регистрация виртуальной камеры «MyOBS Camera»…
kazakh.RegisteringCamera=«MyOBS Camera» виртуалды камерасы тіркелуде…
english.UiLanguage=en
russian.UiLanguage=ru
kazakh.UiLanguage=kk

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[InstallDelete]
; files of the previous version that are gone from the new one (plugins, Qt) must not stay
Type: filesandordirs; Name: "{app}\bin"
Type: filesandordirs; Name: "{app}\data"
Type: filesandordirs; Name: "{app}\obs-plugins"

[Files]
Source: "{#SourceDir}\*"; DestDir: "{app}"; Excludes: "*.pdb,*.ilk,myobs-vcam64.dll,myobs-vcam32.dll,myobs-vcam-test.exe,myobs-tests.exe,myobs-drift-test.exe,myobs-control-test.exe,myobs-call-test.exe,myobs-zoom-test.exe,myobs-zoom-bridge-mock.exe,myobs-encoder-test.exe,zoom\*"; Flags: ignoreversion recursesubdirs createallsubdirs
; the virtual camera's module may be in use (an application or Windows' Frame Server has the camera open): replaced
; after a restart then, never a failed install
Source: "{#SourceDir}\bin\64bit\myobs-vcam64.dll"; DestDir: "{app}\bin\64bit"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "{#SourceDir}\bin\32bit\myobs-vcam32.dll"; DestDir: "{app}\bin\32bit"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "{#Redist}"; DestDir: "{tmp}"; DestName: "vc_redist.x64.exe"; Flags: deleteafterinstall

[Icons]
Name: "{group}\MyOBS"; Filename: "{app}\{#MyAppExe}"; WorkingDir: "{app}\bin\64bit"
; MyOBS Encoder: clips to the working codec before the show (encoder/, its own icon)
Name: "{group}\MyOBS Encoder"; Filename: "{app}\{#EncoderExe}"; WorkingDir: "{app}\bin\64bit"
Name: "{group}\{cm:UninstallProgram,MyOBS}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\MyOBS"; Filename: "{app}\{#MyAppExe}"; WorkingDir: "{app}\bin\64bit"; Tasks: desktopicon
Name: "{autodesktop}\MyOBS Encoder"; Filename: "{app}\{#EncoderExe}"; WorkingDir: "{app}\bin\64bit"; Tasks: desktopicon

[Registry]
Root: HKA; Subkey: "Software\Classes\.myobs"; ValueType: string; ValueName: ""; ValueData: "MyOBS.Project"; Flags: uninsdeletevalue
Root: HKA; Subkey: "Software\Classes\.myobs\OpenWithProgids"; ValueType: string; ValueName: "MyOBS.Project"; ValueData: ""; Flags: uninsdeletevalue
Root: HKA; Subkey: "Software\Classes\MyOBS.Project"; ValueType: string; ValueName: ""; ValueData: "{cm:ProjectFileType}"; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\Classes\MyOBS.Project\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\{#MyAppExe},1"
Root: HKA; Subkey: "Software\Classes\MyOBS.Project\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#MyAppExe}"" ""%1"""
Root: HKA; Subkey: "Software\Classes\Applications\myobs.exe\SupportedTypes"; ValueType: string; ValueName: ".myobs"; ValueData: ""; Flags: uninsdeletekey
; interface language of a first install = the installer's language (QSettings "ui/language"); a computer
; that already has MyOBS settings keeps its own (Russian for the Russian-only versions)
Root: HKCU; Subkey: "Software\MyOBS\MyOBS\ui"; ValueType: string; ValueName: "language"; ValueData: "{cm:UiLanguage}"; Check: FreshSettings
; a crash the program cannot catch itself (a fast fail 0xC0000409, a corrupted stack) is dumped by Windows Error
; Reporting into the same folder as MyOBS's own reports: %LOCALAPPDATA%\MyOBS\crashes (the crashing user's)
Root: HKLM; Subkey: "SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\myobs.exe"; ValueType: expandsz; ValueName: "DumpFolder"; ValueData: "%LOCALAPPDATA%\MyOBS\crashes"; Flags: uninsdeletekey; Check: IsAdminInstallMode
Root: HKLM; Subkey: "SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\myobs.exe"; ValueType: dword; ValueName: "DumpType"; ValueData: "1"; Check: IsAdminInstallMode
Root: HKLM; Subkey: "SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\myobs.exe"; ValueType: dword; ValueName: "DumpCount"; ValueData: "10"; Check: IsAdminInstallMode

[Run]
Filename: "{tmp}\vc_redist.x64.exe"; Parameters: "/install /quiet /norestart"; StatusMsg: "{cm:InstallingVCRedist}"; Check: VCRedistNeeded; Flags: waituntilterminated
; «MyOBS Camera»: Windows 11 - the Media Foundation camera (browsers, Store apps, every program), Windows 10 - the
; DirectShow filter (64- and 32-bit); administrator rights of the installer (plugins/myobs-vcam/setup-tool.cpp)
Filename: "{app}\bin\64bit\myobs-vcam-setup.exe"; Parameters: "install"; StatusMsg: "{cm:RegisteringCamera}"; Flags: runhidden waituntilterminated
Filename: "{app}\{#MyAppExe}"; Description: "{cm:LaunchProgram,MyOBS}"; WorkingDir: "{app}\bin\64bit"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "{app}\bin\64bit\myobs-vcam-setup.exe"; Parameters: "uninstall"; Flags: runhidden waituntilterminated; RunOnceId: "RemoveMyOBSCamera"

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

{ no MyOBS settings on this computer yet (a first install) }
function FreshSettings: Boolean;
begin
  Result := not RegKeyExists(HKCU, 'Software\MyOBS\MyOBS');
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
