#include "MediaLibrary.h"

#include <algorithm>
#include <filesystem>

namespace lockking {

MediaLibrary::~MediaLibrary() {
    Stop();
}

void MediaLibrary::SetFolders(const std::vector<std::wstring>& folders, bool autoUpdate,
    ChangedCallback callback) {
    StopWatching();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        folders_ = folders;
        autoUpdate_ = autoUpdate;
        callback_ = std::move(callback);
        tracks_.clear();
    }
    // 初始扫描放到后台线程，避免大目录阻塞 UI（设置窗口 / 启动）。
    scanThread_ = std::thread(&MediaLibrary::ScanAndNotify, this);
    if (autoUpdate) {
        StartWatching();
    }
}

void MediaLibrary::ScanAndNotify() {
    Rescan();
    ChangedCallback callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        callback = callback_;
    }
    if (callback) {
        callback();
    }
}

void MediaLibrary::Stop() {
    StopWatching();
}

std::vector<AudioTrack> MediaLibrary::SnapshotTracks() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return tracks_;
}

std::size_t MediaLibrary::TrackCount() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return tracks_.size();
}

void MediaLibrary::Rescan() {
    std::lock_guard<std::mutex> scanLock(scanMutex_);
    std::vector<AudioTrack> scanned;
    std::uint64_t id = 1;
    std::vector<std::wstring> folders;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        folders = folders_;
    }
    for (const std::wstring& folder : folders) {
        std::error_code ec;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(
                folder, std::filesystem::directory_options::skip_permission_denied, ec)) {
            std::error_code isFileEc;
            if (!entry.is_regular_file(isFileEc) || isFileEc) {
                continue;
            }
            const std::wstring path = entry.path().wstring();
            if (!Playlist::IsSupported(path)) {
                continue;
            }
            AudioTrack track;
            track.id = id++;
            track.filePath = path;
            scanned.push_back(std::move(track));
        }
    }
    // 按路径不区分大小写排序后去重。
    std::sort(scanned.begin(), scanned.end(), [](const AudioTrack& a, const AudioTrack& b) {
        return CompareStringOrdinal(a.filePath.c_str(), -1, b.filePath.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    });
    scanned.erase(std::unique(scanned.begin(), scanned.end(),
        [](const AudioTrack& a, const AudioTrack& b) {
            return CompareStringOrdinal(a.filePath.c_str(), -1, b.filePath.c_str(), -1, TRUE) == CSTR_EQUAL;
        }), scanned.end());
    for (std::size_t i = 0; i < scanned.size(); ++i) {
        scanned[i].id = static_cast<std::uint64_t>(i) + 1;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        tracks_ = std::move(scanned);
    }
}

void MediaLibrary::StartWatching() {
    stop_ = false;
    changedPending_ = false;
    debounceThread_ = std::thread(&MediaLibrary::DebounceLoop, this);
    std::vector<std::wstring> folders;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        folders = folders_;
    }
    for (const std::wstring& folder : folders) {
        watchThreads_.emplace_back(&MediaLibrary::WatchLoop, this, folder);
    }
}

void MediaLibrary::StopWatching() {
    stop_ = true;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (HANDLE handle : watchHandles_) {
            if (handle != nullptr && handle != INVALID_HANDLE_VALUE) {
                // 取消可能阻塞在另一线程的同步 ReadDirectoryChangesW，确保 join 不挂起。
                CancelIoEx(handle, nullptr);
                CloseHandle(handle);
            }
        }
        watchHandles_.clear();
    }
    for (std::thread& t : watchThreads_) {
        if (t.joinable()) {
            t.join();
        }
    }
    watchThreads_.clear();
    if (debounceThread_.joinable()) {
        debounceThread_.join();
    }
    if (scanThread_.joinable()) {
        scanThread_.join();
    }
}

void MediaLibrary::WatchLoop(const std::wstring& folder) {
    HANDLE dir = CreateFileW(folder.c_str(), FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (dir == INVALID_HANDLE_VALUE) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stop_) {
            CloseHandle(dir);
            return;
        }
        watchHandles_.push_back(dir);
    }
    std::vector<unsigned char> buffer(64 * 1024);
    while (!stop_) {
        DWORD bytes = 0;
        const BOOL ok = ReadDirectoryChangesW(dir, buffer.data(),
            static_cast<DWORD>(buffer.size()), TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                FILE_NOTIFY_CHANGE_LAST_WRITE,
            &bytes, nullptr, nullptr);
        if (!ok) {
            break;
        }
        changedPending_ = true;
    }
}

void MediaLibrary::DebounceLoop() {
    while (!stop_) {
        if (!changedPending_.load()) {
            // 分片睡眠，便于 Stop() 及时返回，避免关闭监听时卡顿。
            Sleep(50);
            continue;
        }
        for (int slice = 0; slice < 10 && !stop_; ++slice) {
            Sleep(50); // 合并短时间内的多次变化（约 500ms）
        }
        if (stop_) {
            break;
        }
        changedPending_ = false;
        Rescan();
        ChangedCallback callback;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            callback = callback_;
        }
        if (callback) {
            callback();
        }
    }
}

} // namespace lockking
