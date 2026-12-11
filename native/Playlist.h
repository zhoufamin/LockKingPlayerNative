#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace lockking {

enum class PlaybackMode : int {
    Sequential = 0,
    RepeatAll = 1,
    RepeatOne = 2,
    Shuffle = 3,
};

// 播放列表列：用于列标题点击排序与详情绘制。
enum class PlaylistColumn : int {
    Number = 0,
    Title = 1,
    Artist = 2,
    Album = 3,
    Duration = 4,
};

struct AudioTrack {
    std::uint64_t id = 0;
    std::wstring filePath;
    std::wstring title;
    std::wstring artist;
    std::wstring album;
    double durationSeconds = 0.0;
    bool metadataLoaded = false;

    std::wstring DisplayName() const;
    std::wstring Extension() const;
};

class Playlist {
public:
    const std::vector<AudioTrack>& Tracks() const noexcept;
    const AudioTrack* CurrentTrack() const noexcept;
    const AudioTrack* FindById(std::uint64_t id) const noexcept;
    const AudioTrack* FindByPath(const std::wstring& path) const;
    int CurrentIndex() const noexcept;
    std::uint64_t CurrentId() const noexcept;

    static bool IsSupported(const std::wstring& path);

    int AddFiles(const std::vector<std::wstring>& paths);
    bool SetCurrentById(std::uint64_t id);
    bool SetTrackMetadata(std::uint64_t id, std::wstring title, std::wstring artist,
        std::wstring album, double durationSeconds);
    const AudioTrack* SelectFirst() noexcept;
    bool RemoveIds(const std::vector<std::uint64_t>& ids);
    void Clear() noexcept;
    void SortByName();
    void SortByPath();
    // 按指定列排序；Number 列升序表示恢复当前顺序，降序表示反转。
    void SortByColumn(PlaylistColumn column, bool ascending);
    // 把 ids 中的曲目移动到 beforeId 之前；beforeId 为 0 时移动到末尾。
    bool Reorder(const std::vector<std::uint64_t>& ids, std::uint64_t beforeId);
    // 导入/导出 M3U、M3U8、PLS；返回导入或导出的曲目数，失败返回 -1。
    int ImportPlaylist(const std::wstring& filePath);
    int ExportPlaylist(const std::wstring& filePath) const;
    const AudioTrack* Next(PlaybackMode mode, bool natural) const;
    const AudioTrack* Previous() const noexcept;

private:
    std::vector<AudioTrack> tracks_;
    std::uint64_t currentId_ = 0;
    std::uint64_t nextId_ = 1;
};

} // namespace lockking
