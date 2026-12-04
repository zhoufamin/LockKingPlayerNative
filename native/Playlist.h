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
    const AudioTrack* Next(PlaybackMode mode, bool natural) const;
    const AudioTrack* Previous() const noexcept;

private:
    std::vector<AudioTrack> tracks_;
    std::uint64_t currentId_ = 0;
    std::uint64_t nextId_ = 1;
};

} // namespace lockking
