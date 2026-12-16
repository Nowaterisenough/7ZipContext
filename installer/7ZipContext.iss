; NestZip - Inno Setup Script
; Requires Inno Setup 6.3+ (https://jrsoftware.org/isinfo.php)

#define MyAppName "NestZip"
#ifndef StagingDir
  #define StagingDir "..\build\install"
#endif
#define MyAppVersion GetStringFileInfo(StagingDir + "\7ZipContextApp.exe", "ProductVersion")
#define MyAppPublisher "7ZipContext"
#define MyAppURL "https://github.com/Nowaterisenough/NestZip"

[Setup]
AppId={{B8A0B7C1-7C5D-4B3A-9E1F-2A3B4C5D6E7F}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
DefaultDirName={localappdata}\Programs\NestZip
ShowLanguageDialog=no
DisableWelcomePage=yes
DisableDirPage=auto
DisableReadyPage=yes
DisableFinishedPage=yes
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
OutputDir=..\build\installer
OutputBaseFilename=NestZip-{#MyAppVersion}-Setup
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
UninstallDisplayIcon={app}\7ZipContextApp.exe
SetupIconFile=..\Package\Assets\icon.ico

[Languages]
#if FileExists(AddBackslash(CompilerPath) + "Languages\ChineseSimplified.isl")
Name: "chinesesimplified"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"
#endif
Name: "english"; MessagesFile: "compiler:Default.isl"

[Messages]
BeveledLabel=NestZip

[Files]
Source: "{#StagingDir}\*"; DestDir: "{app}"; Excludes: "*.pdb,*.pfx,*.log,*.previous-*.exe"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{userprograms}\NestZip"; Filename: "{app}\7ZipContextApp.exe"; IconFilename: "{app}\Assets\icon.ico"; IconIndex: 0

[Registry]
Root: HKCU; Subkey: "Software\Classes\*\shell\7ZipContext"; ValueType: string; ValueName: "MUIVerb"; ValueData: "NestZip"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\*\shell\7ZipContext"; ValueType: string; ValueName: "Icon"; ValueData: "{app}\7ZipContextApp.exe,0"
Root: HKCU; Subkey: "Software\Classes\*\shell\7ZipContext"; ValueType: string; ValueName: "SubCommands"; ValueData: ""
Root: HKCU; Subkey: "Software\Classes\*\shell\7ZipContext\shell\extract"; ValueType: string; ValueData: "解压并整理…"
Root: HKCU; Subkey: "Software\Classes\*\shell\7ZipContext\shell\extract\command"; ValueType: string; ValueData: """{app}\7ZipContextApp.exe"" --extract ""%1"""
Root: HKCU; Subkey: "Software\Classes\*\shell\7ZipContext\shell\compress"; ValueType: string; ValueData: "添加到压缩包…"
Root: HKCU; Subkey: "Software\Classes\*\shell\7ZipContext\shell\compress\command"; ValueType: string; ValueData: """{app}\7ZipContextApp.exe"" --compress ""%1"""
Root: HKCU; Subkey: "Software\Classes\Directory\shell\7ZipContext"; ValueType: string; ValueName: "MUIVerb"; ValueData: "NestZip"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\Directory\shell\7ZipContext"; ValueType: string; ValueName: "Icon"; ValueData: "{app}\7ZipContextApp.exe,0"
Root: HKCU; Subkey: "Software\Classes\Directory\shell\7ZipContext"; ValueType: string; ValueName: "SubCommands"; ValueData: ""
Root: HKCU; Subkey: "Software\Classes\Directory\shell\7ZipContext\shell\extract"; ValueType: string; ValueData: "解压并整理…"
Root: HKCU; Subkey: "Software\Classes\Directory\shell\7ZipContext\shell\extract\command"; ValueType: string; ValueData: """{app}\7ZipContextApp.exe"" --extract ""%1"""
Root: HKCU; Subkey: "Software\Classes\Directory\shell\7ZipContext\shell\compress"; ValueType: string; ValueData: "添加到压缩包…"
Root: HKCU; Subkey: "Software\Classes\Directory\shell\7ZipContext\shell\compress\command"; ValueType: string; ValueData: """{app}\7ZipContextApp.exe"" --compress ""%1"""

[Run]
Filename: "powershell.exe"; Parameters: "-ExecutionPolicy Bypass -File ""{app}\register.ps1"""; Flags: runhidden waituntilterminated; StatusMsg: "正在注册右键菜单扩展..."
Filename: "{app}\7ZipContextApp.exe"; WorkingDir: "{app}"; Flags: nowait skipifsilent

[UninstallRun]
Filename: "powershell.exe"; Parameters: "-ExecutionPolicy Bypass -File ""{app}\unregister.ps1"""; Flags: runhidden waituntilterminated
