#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Playlist.h"

namespace lockking {

// 媒体库：维护一组目录及其扫描出的音频文件，可选地监听目录变化并自动刷新。
class MediaLibrary {
public:
    using ChangedCallback = std::function<void()>;

    MediaLibrary() = default;
    ~MediaLibrary();

    // 设置目录集合；autoUpdate=true 时启动后台监听，变化后经 callback 通知（在后台线程回调）。
    // 初始扫描在后台线程执行，完成后同样经 callback 通知，不阻塞调用方。
    void SetFolders(const std::vector<std::wstring>& folders, bool autoUpdate,
        ChangedCallback callback = ChangedCallback{});
    void Stop();

    // 线程安全地取一份曲目快照（UI 线程读取时用）。
    std::vector<AudioTrack> SnapshotTracks() const;
    std::size_t TrackCount() const noexcept;

private:
    void Rescan();
    void ScanAndNotify();
    void StartWatching();
    void StopWatching();
    void WatchLoop(const std::wstring& folder);
    void DebounceLoop();

    mutable std::mutex mutex_;
    std::mutex scanMutex_;
    std::vector<std::wstring> folders_;
    std::vector<AudioTrack> tracks_;
    bool autoUpdate_ = false;
    ChangedCallback callback_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> changedPending_{false};
    std::vector<HANDLE> watchHandles_;
    std::vector<std::thread> watchThreads_;
    std::thread debounceThread_;
    std::thread scanThread_;
};

} // namespace lockking
