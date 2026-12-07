#pragma once

#include <windows.h>

// 核心 DLL 与外壳 EXE 之间的唯一跨模块接口。
// 只使用 Windows 原始类型，避免在模块边界传递 STL 对象。

#ifdef LOCKKING_CORE_EXPORTS
#define LOCKKING_CORE_API __declspec(dllexport)
#elif defined(LOCKKING_CORE_STATIC)
#define LOCKKING_CORE_API
#else
#define LOCKKING_CORE_API __declspec(dllimport)
#endif

// 运行播放器主消息循环。instance 为外壳 EXE 的模块句柄，
// 资源（图标、对话框模板、manifest）仍保存在 EXE 中。
extern "C" LOCKKING_CORE_API int __stdcall LockKingRun(HINSTANCE instance, int showCommand);

namespace lockking {

// EXE 模块句柄，供 DLL 内部加载 EXE 资源与定位可执行文件目录。
HINSTANCE AppInstance();

} // namespace lockking
