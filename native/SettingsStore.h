#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "Playlist.h"

namespace lockking {

struct SavedPlaylist {
    std::wstring name;
    std::vector<std::wstring> tracks;
    std::wstring currentTrackPath;
};

struct SavedWindowBounds {
    int x = 0;
    int y = 0;
    int width = 270;
    int height = 168;
    bool visible = false;
    bool attached = false;
    int offsetX = 0;
    int offsetY = 0;
};

struct AppSettings {
    int volume = 75;
    bool isMuted = false;
    PlaybackMode playbackMode = PlaybackMode::RepeatAll;
    std::vector<std::wstring> playlist;
    std::wstring currentTrackPath;
    std::vector<SavedPlaylist> playlists;
    int currentPlaylistIndex = 0;
    std::optional<int> windowX;
    std::optional<int> windowY;
    int windowWidth = 270;
    int windowHeight = 168;
    bool miniMode = false;
    std::optional<int> miniWindowX;
    std::optional<int> miniWindowY;
    int miniLyricsWidth = 200;
    std::optional<SavedWindowBounds> miniLyricsWindow;
    std::optional<SavedWindowBounds> lyricsWindow;
    std::optional<SavedWindowBounds> playlistWindow;
    std::optional<SavedWindowBounds> equalizerWindow;
    bool alwaysOnTop = false;
    bool equalizerEnabled = false;
    std::array<float, 10> equalizerGains{};
};

class SettingsStore {
public:
    SettingsStore();

    AppSettings Load() const;
    void Save(const AppSettings& settings) const;
    const std::wstring& Path() const noexcept;

private:
    std::wstring path_;
};

} // namespace lockking
