#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "LrcReader.h"

namespace lockking {

// 搜索到的一首候选歌曲；手动搜索界面用它展示歌名、歌手与时长。
struct OnlineLyricsCandidate {
    std::uint64_t id = 0;
    std::wstring title;
    std::wstring artist;
    std::wstring album;
    double durationSeconds = 0.0;
};

struct OnlineLyricsSearchResult {
    std::wstring query;
    std::vector<OnlineLyricsCandidate> items;
};

class OnlineLyricsWorker {
public:
    struct Task {
        enum class Kind { Auto = 0, ById = 1, Search = 2 };

        std::uint64_t trackId = 0;
        std::wstring filePath;
        std::wstring title;
        std::wstring artist;
        double durationSeconds = 0.0;
        Kind kind = Kind::Auto;
        std::wstring query;
        std::uint64_t songId = 0;
    };

    struct Result {
        std::uint64_t trackId = 0;
        std::wstring filePath;
        std::vector<LrcLine> lines;
        // true 表示用户在手动搜索结果中选定；失败时也会回传，便于界面提示。
        bool manual = false;
    };

    OnlineLyricsWorker(HWND window, UINT readyMessage, UINT searchMessage);
    ~OnlineLyricsWorker();

    // 按标题/歌手自动匹配并下载歌词。
    void Request(Task task);
    // 下载指定歌曲 ID 的歌词，并缓存到该音频路径。
    void RequestById(std::uint64_t trackId, const std::wstring& filePath, std::uint64_t songId);
    // 按关键字搜索候选歌曲，结果通过 searchMessage 通知。
    void Search(std::wstring query);
    std::vector<Result> DrainResults();
    std::vector<OnlineLyricsSearchResult> DrainSearchResults();
    void Stop();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lockking
