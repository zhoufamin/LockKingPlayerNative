#pragma once

#include <string>
#include <vector>

namespace lockking {

struct LrcLine {
    double timeSeconds = 0.0;
    std::wstring text;
};

namespace LrcReader {

std::vector<LrcLine> LoadForTrack(const std::wstring& audioPath);
std::vector<LrcLine> LoadFile(const std::wstring& lrcPath);
std::vector<LrcLine> Parse(const std::wstring& content);
int CurrentIndex(const std::vector<LrcLine>& lines, double position);
// 音频文件对应的同名 LRC 歌词路径（不检查文件是否存在）。
std::wstring LrcPathForTrack(const std::wstring& audioPath);

} // namespace LrcReader
} // namespace lockking
