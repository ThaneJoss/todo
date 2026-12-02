#ifndef AppVersion
  #define AppVersion "1.0.0"
#endif
#ifndef SourceExe
  #define SourceExe AddBackslash(SourcePath) + "..\build\Release\DesktopTodo.exe"
#endif
#ifndef OutputDir
  #define OutputDir AddBackslash(SourcePath) + "..\dist"
#endif

[Setup]
AppId={{12776670-328F-48B0-9DD4-DC2E5897AACE}
AppName=桌面待办
AppVersion={#AppVersion}
VersionInfoVersion={#AppVersion}
VersionInfoProductName=DesktopTodo
VersionInfoDescription=桌面待办安装程序
DefaultDirName={localappdata}\Programs\DesktopTodo
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
DisableProgramGroupPage=yes
UninstallDisplayIcon={app}\DesktopTodo.exe
SetupIconFile=..\src\app.ico
OutputDir={#OutputDir}
OutputBaseFilename=DesktopTodo-Setup-x64
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes
RestartApplications=no

[Files]
Source: "{#SourceExe}"; DestDir: "{app}"; DestName: "DesktopTodo.exe"; Flags: ignoreversion

[Icons]
Name: "{userprograms}\桌面待办"; Filename: "{app}\DesktopTodo.exe"

[Run]
Filename: "{app}\DesktopTodo.exe"; Description: "{cm:LaunchProgram,桌面待办}"; Flags: nowait postinstall skipifsilent
