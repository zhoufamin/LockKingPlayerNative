#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace lockking {

enum class ConvertFormat {
    Mp3,
    Wav,
    Wma,
    M4a,
};

struct ConvertFormatInfo {
    ConvertFormat format;
    const wchar_t* displayName;
    const wchar_t* extension; // 不含点
};

// 支持的输出格式列表（按显示顺序）。
const std::vector<ConvertFormatInfo>& ConvertFormatList();

// 取目标格式的扩展名（不含点，例如 L"mp3"）。
std::wstring ConvertExtension(ConvertFormat format);

// 同步转换单个音频文件，在调用线程上执行（建议放到后台线程）。
//   inputPath   - 源文件
//   outputPath  - 输出文件完整路径
//   format      - 目标格式
//   bitrateKbps - 输出码率（kbps）；WAV 无损输出忽略此参数
//   cancel      - 外部置为 true 时尽量提前中止
//   progress    - 回调，参数为当前文件进度 0.0~1.0（已做节流，约每 1% 一次）
//   error       - 失败时的原因描述
// 返回 true 表示成功。
bool ConvertAudioFile(const std::wstring& inputPath,
                      const std::wstring& outputPath,
                      ConvertFormat format,
                      int bitrateKbps,
                      std::atomic<bool>& cancel,
                      const std::function<void(double fileProgress)>& progress,
                      std::wstring& error);

} // namespace lockking
