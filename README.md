# 开锁哥17787860873

一款免费、轻巧的经典本地音乐播放器，使用 C++17 和 Win32 原生实现。

## 功能

- 播放 MP3、WAV、FLAC、WMA、M4A、AAC、OGG 等本地音频。
- 多播放列表、播放模式、歌词、实时频谱和十段均衡器。
- 迷你模式、托盘运行、音量调节及常用快捷键。
- 自动保存播放列表、窗口位置与播放器设置。

## 下载与系统要求

官网下载：https://www.zsfks.top/player.php

当前版本：1.0.1.0。发布文件为需要安装的 EXE 安装包，安装后由外壳程序 `开锁哥17787860873.exe` 与核心组件 `LockKingPlayerCore.dll` 组成（绿色版为独立单 exe），支持 Windows 7 SP1、8、8.1、10 和 11。

## 从源码构建

需要 Visual Studio 2022 Build Tools（含“使用 C++ 的桌面开发”组件）、Windows 10/11 SDK 和 Inno Setup 6。项目使用 v143 工具集、Release|Win32 和静态 CRT `/MT`。

```powershell
msbuild .\native\LockKingPlayerNative.vcxproj /m /p:Configuration=Release /p:Platform=Win32
& 'C:\Program Files (x86)\Inno Setup 6\ISCC.exe' .\installer\LockKingPlayer.iss
```

输出安装包：`publish-native/LockKingPlayerSetup_1.0.1.0_x86.exe`。安装与卸载均为简体中文界面，提供安装位置选择、开始菜单、可选桌面快捷方式及卸载程序，不删除用户已有的播放列表和设置。

公开仓库仅包含原生源码、必要资源及构建配置，不包含网站、Microsoft Store 打包文件、测试音乐或本地生成物。

## 隐私

播放器不会向网络系统传输个人信息。设置和播放列表仅保存在本机；官网和邮箱仅在用户主动点击时调用系统程序打开。隐私说明：https://zhoufamin.github.io/zhou/privacy

## 第三方组件

OGG 解码使用 `stb_vorbis`，保留原文件中的 MIT/Public Domain 双许可声明。详见 `THIRD_PARTY_NOTICES.md`。

## Code signing policy

本项目计划使用 “Free code signing provided by SignPath.io, certificate by SignPath Foundation”。Author、Reviewer 和 Approver 初始均为周师，相关账号必须启用 MFA。

签名对象为 `LockKingPlayerSetup_1.0.1.0_x86.exe` 安装包，而非独立运行的绿色版 EXE。每次签名发布都应人工批准，并核对源码提交、GitHub Actions 构建记录及 SHA-256。SignPath 获批前的发布文件必须明确标注为未签名；获批后也不将代码签名等同于所有设备必然通过 SmartScreen 或智能应用控制。
