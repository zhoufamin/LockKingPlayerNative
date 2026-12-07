#include <windows.h>

#include "CoreApi.h"

// 安装版：外壳 EXE 只负责把模块句柄与启动参数交给核心 DLL，
// 界面、播放引擎与业务逻辑均由 LockKingPlayerCore.dll 实现。
// 绿色版工程直接编译核心源码，仍是独立单 exe。
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand) {
    return LockKingRun(instance, showCommand);
}
