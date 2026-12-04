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
int CurrentIndex(const std::vector<LrcLine>& lines, double position);

} // namespace LrcReader
} // namespace lockking
