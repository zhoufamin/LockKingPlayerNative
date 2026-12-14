# 开锁哥17787860873

一款免费、轻巧的经典本地音乐播放器，使用 C++17 和 Win32 原生实现。

作者：周师

## 功能

- 播放 MP3、WAV、FLAC、WMA、M4A、AAC、OGG 等本地音频。
- 多播放列表、播放模式、歌词、实时频谱和十段均衡器。
- 播放列表支持列标题排序（序号/标题/歌手/专辑/时长）、鼠标拖拽排序、Shift/Ctrl 多选、导入导出 M3U/M3U8/PLS，以及一键定位当前播放歌曲；宽面板下显示歌手、专辑和时长列，窄面板自动精简为标题与时长。
- 迷你模式、托盘运行、音量调节及常用快捷键。
- 内置“浅蓝黑绿”“暖夜金橙”“墨影青蓝”“玫瑰金”“森林翠绿”“极地冰蓝”“曜石红焰”七套皮肤，可在设置中即时切换，也可恢复经典界面；用户可往安装目录的 `skins` 子目录添加自定义皮肤。
- 自动保存播放列表、窗口位置与播放器设置。

## 下载与系统要求

官网下载：https://www.zsfks.top/player.php

当前版本：1.0.8.0。发布文件为需要安装的 EXE 安装包，安装后由外壳程序 `开锁哥17787860873.exe` 与核心组件 `LockKingPlayerCore.dll` 组成（绿色版为独立单 exe），支持 Windows 7 SP1、8、8.1、10 和 11。

## 从源码构建

需要 Visual Studio 2022 Build Tools（含“使用 C++ 的桌面开发”组件）、Windows 10/11 SDK、Python 3.10 或更高版本和 Inno Setup 6。项目使用 v143 工具集、Release|Win32 和静态 CRT `/MT`。

```powershell
python .\tools\generate_skins.py
msbuild .\native\LockKingPlayerNative.vcxproj /m /p:Configuration=Release /p:Platform=Win32
& 'C:\Program Files (x86)\Inno Setup 6\ISCC.exe' .\installer\LockKingPlayer.iss
```

输出安装包：`publish-native/LockKingPlayerSetup_1.0.8.0_x86.exe`。安装与卸载均为简体中文界面，提供安装位置选择、开始菜单、可选桌面快捷方式及卸载程序，不删除用户已有的播放列表和设置。

`skins/` 下的七套内置皮肤由 `tools/generate_skins.py` 用 Python 标准库生成，仓库只保留各皮肤的 `skin.ini` 配色配置，不提交生成的 BMP 位图或 `native/skins.pack`。若需修改配色后重新生成，运行 `python tools/generate_skins.py` 再重新构建安装包即可。自定义皮肤目录需至少包含 `player_skin.bmp`、`mini_skin.bmp`，其余按钮与面板位图命名可参照内置皮肤。切换到资源不完整的皮肤时会保留当前皮肤，不会让界面退回无皮肤状态。可选的 `skin.ini` 支持 UTF-8、UTF-8 BOM、UTF-16 LE/BE 编码，`[Skin]` 节可配置 `Name`（显示名称）、`Accent`、`AccentDim`、`Text`、`Muted`、`Border`、`Background`、`Screen`、`TitleTop`、`TitleBottom`、`BodyTop`、`BodyBottom` 等主题色（`#RRGGBB` 或 `R,G,B`），播放器文字、频谱、按钮底色与列表颜色会随皮肤一起变化。按钮位图（如 `play.bmp`）请做成 32 位带 alpha 通道的透明图片：背景 alpha=0、图标 alpha=255、边缘用半透明抗锯齿，程序会用 alpha 混合绘制并透出下方皮肤背景；24 位位图仍按洋红透明键兼容。

公开仓库仅包含原生源码、必要资源及构建配置，不包含网站、Microsoft Store 打包文件、测试音乐或本地生成物。

## 隐私

播放器不会向网络系统传输个人信息。设置和播放列表仅保存在本机；仅在用户主动使用“搜索在线歌词”时，将歌名与歌手关键词发送至第三方公开歌词接口，官网和邮箱仅在用户主动点击时调用系统程序打开。

隐私政策：https://zhoufamin.github.io/LockKingPlayerNative/privacy.html
用户协议：https://zhoufamin.github.io/LockKingPlayerNative/terms.html

## 第三方组件

OGG 解码使用 `stb_vorbis`，保留原文件中的 MIT/Public Domain 双许可声明。详见 `THIRD_PARTY_NOTICES.md`。

## 代码签名政策

本项目计划使用 “Free code signing provided by SignPath.io, certificate by SignPath Foundation”。作者、审核者和批准者初始均为周师，相关账号必须启用多重身份验证（MFA）。

签名对象为 `LockKingPlayerSetup_1.0.8.0_x86.exe` 安装包，而非独立运行的绿色版 EXE。每次签名发布都应人工批准，并核对源码提交、GitHub Actions 构建记录及 SHA-256。SignPath 获批前的发布文件必须明确标注为未签名；获批后也不将代码签名等同于所有设备必然通过 SmartScreen 或智能应用控制。
