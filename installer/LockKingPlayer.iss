#define MyAppName "开锁哥17787860873"
#define MyAppVersion "1.0.6.0"
#define MyAppPublisher "周师开锁服务部"
#define MyAppURL "https://www.zsfks.top/"
#define MyAppExeName "开锁哥17787860873.exe"

[Setup]
AppId={{7D4B0C62-8B5F-4A63-9C3A-1C1B5D35F101}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}
AppUpdatesURL={#MyAppURL}player.php
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
AllowNoIcons=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
LicenseFile=License.zh-CN.txt
ShowLanguageDialog=no
OutputDir=..\publish-native
OutputBaseFilename=LockKingPlayerSetup_1.0.6.0_x86
SetupIconFile=..\logo.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
MinVersion=6.1sp1
CloseApplications=yes
RestartApplications=no
VersionInfoVersion={#MyAppVersion}
VersionInfoCompany={#MyAppPublisher}
VersionInfoDescription=开锁哥音乐播放器 安装版
VersionInfoProductName={#MyAppName}
VersionInfoProductVersion={#MyAppVersion}
VersionInfoCopyright=Copyright (c) 2026 周师

[Languages]
Name: "chinesesimplified"; MessagesFile: "ChineseSimplified.isl"

[Messages]
ConfirmDeleteSharedFileTitle=是否删除共享文件？
ConfirmDeleteSharedFile2=系统发现以下共享文件已不再被任何程序使用。是否删除该共享文件？%n%n如果仍有程序使用此文件，删除后这些程序可能无法正常运行。如果不确定，请选择“否”。保留该文件不会对系统造成损害。
ConfirmUninstall=确定要从计算机中完全卸载 %1 及其全部组件吗？
OnlyAdminCanUninstall=只有具有管理员权限的用户才能卸载此软件。
SharedFileNameLabel=文件名：
SharedFileLocationLabel=位置：
ShutdownBlockReasonInstallingApp=正在安装 %1。
ShutdownBlockReasonUninstallingApp=正在卸载 %1。
StatusUninstalling=正在卸载 %1...
UninstallDataCorrupted=卸载数据文件“%1”已损坏，无法卸载。
UninstalledAll=%1 已成功从您的计算机中卸载。
UninstalledAndNeedsRestart=要完成 %1 的卸载，必须重新启动计算机。%n%n现在重新启动吗？
UninstalledMost=%1 卸载完成。%n%n某些组件无法删除，您可以手动删除它们。
UninstallOnlyOnWin64=此安装只能在 64 位 Windows 上卸载。
UninstallOpenError=无法打开卸载数据文件“%1”，无法卸载。
UninstallStatusLabel=正在从计算机中移除 %1，请稍候。
UninstallUnknownEntry=在卸载记录中发现未知条目（%1）。
UninstallUnsupportedVer=此卸载程序无法识别卸载记录文件“%1”的格式，无法卸载。
WizardUninstalling=卸载状态

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式"; GroupDescription: "其他任务："

[Files]
Source: "..\build-native\{#MyAppExeName}"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\build-native\LockKingPlayerCore.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\skins\*"; DestDir: "{app}\skins"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "settings.ini"; DestDir: "{app}"; Flags: onlyifdoesntexist uninsneveruninstall
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\THIRD_PARTY_NOTICES.md"; DestDir: "{app}"; Flags: ignoreversion

[InstallDelete]
Type: files; Name: "{app}\defaults.ini"
Type: files; Name: "{group}\{#MyAppName}.lnk"
Type: files; Name: "{autodesktop}\{#MyAppName}.lnk"

[Icons]
Name: "{group}\开锁哥"; Filename: "{app}\{#MyAppExeName}"
Name: "{group}\卸载 {#MyAppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\开锁哥"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "启动 {#MyAppName}"; Flags: nowait postinstall skipifsilent
