#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "Playlist.h"

namespace lockking {

struct DesktopLyricsSettings {
    bool visible = false;
    int x = 100;
    int y = 100;
    int width = 320;
    bool locked = false;
    int fontSize = 28;
    COLORREF color = RGB(255, 255, 255);
    // 桌面歌词三色渐变的中间色、终点色（默认与起点色相同，即单色）。
    COLORREF color2 = RGB(255, 255, 255);
    COLORREF color3 = RGB(255, 255, 255);
};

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
    bool trackInfoPopup = true;
    std::vector<std::wstring> mediaLibraryFolders;
    bool mediaLibraryAutoUpdate = true;
    DesktopLyricsSettings desktopLyrics;
    bool lyricsAutoFit = true;
    bool lyricsFullscreen = false;
    COLORREF lyricsColor = RGB(225, 249, 255);
    // 三种歌词的字号独立调节：面板歌词、全屏歌词（桌面歌词在 desktopLyrics.fontSize）。
    int panelLyricsFontSize = 16;
    int fullscreenLyricsFontSize = 28;
    // 面板歌词用 lyricsColor，桌面歌词用 desktopLyrics.color，全屏歌词独立。
    COLORREF fullscreenLyricsColor = RGB(225, 249, 255);
    // 面板 / 全屏歌词三色渐变的中间色、终点色。
    COLORREF lyricsColor2 = RGB(225, 249, 255);
    COLORREF lyricsColor3 = RGB(225, 249, 255);
    COLORREF fullscreenLyricsColor2 = RGB(225, 249, 255);
    COLORREF fullscreenLyricsColor3 = RGB(225, 249, 255);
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
