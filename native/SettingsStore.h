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
    bool visible = true;
    int x = 520;
    int y = 951;
    int width = 931;
    bool locked = false;
    int fontSize = 41;
    COLORREF color = RGB(255, 0, 0);
    // 桌面歌词三色渐变的中间色、终点色。
    COLORREF color2 = RGB(128, 128, 128);
    COLORREF color3 = RGB(255, 0, 128);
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
    // 当前皮肤标识；"经典界面" 表示不使用皮肤，其余为 skins 下的目录名。
    std::wstring skinName = L"经典界面";
    int volume = 50;
    bool isMuted = false;
    // 播放声音淡入淡出（开始/恢复播放时淡入，暂停/停止时淡出）。
    bool fadeEnabled = true;
    // 淡入淡出时长（毫秒），0~2000。
    int fadeDurationMs = 926;
    // 启动软件时自动播放上次的歌曲。
    bool autoPlayOnStartup = false;
    PlaybackMode playbackMode = PlaybackMode::RepeatAll;
    std::vector<std::wstring> playlist;
    std::wstring currentTrackPath;
    std::vector<SavedPlaylist> playlists;
    int currentPlaylistIndex = 0;
    // 播放列表列排序状态（0=序号 1=标题 2=歌手 3=专辑 4=时长）。
    int playlistSortColumn = 0;
    bool playlistSortAscending = true;
    std::optional<int> windowX = 605;
    std::optional<int> windowY = 167;
    int windowWidth = 270;
    int windowHeight = 168;
    bool miniMode = false;
    std::optional<int> miniWindowX = 733;
    std::optional<int> miniWindowY = 16;
    int miniLyricsWidth = 322;
    std::optional<SavedWindowBounds> miniLyricsWindow = SavedWindowBounds{ 933, 16, 322, 25, true, true, 200, 0 };
    std::optional<SavedWindowBounds> lyricsWindow = SavedWindowBounds{ 875, 167, 322, 484, true, true, 270, 0 };
    std::optional<SavedWindowBounds> playlistWindow = SavedWindowBounds{ 605, 335, 270, 200, true, true, 0, 168 };
    std::optional<SavedWindowBounds> equalizerWindow = SavedWindowBounds{ 605, 651, 270, 168, true, false, 0, 484 };
    bool alwaysOnTop = false;
    bool equalizerEnabled = true;
    std::array<float, 10> equalizerGains{ 3.0f, 2.0f, 1.0f, 0.0f, -1.0f, 0.0f, 1.0f, 2.0f, 3.0f, 3.0f };
    bool trackInfoPopup = true;
    std::vector<std::wstring> mediaLibraryFolders;
    bool mediaLibraryAutoUpdate = false;
    DesktopLyricsSettings desktopLyrics;
    bool lyricsAutoFit = true;
    // 卡拉OK模式：面板歌词当前行按时间从左到右扫光。
    bool lyricsKaraoke = false;
    // 单行显示（桌面歌词）。
    bool lyricsSingleLine = true;
    // 面板歌词附加行距（像素，0~16）。
    int lyricsLineSpacing = 0;
    // 桌面歌词文字距窗口左右边缘的像素。
    int lyricsPaddingX = 159;
    // 歌词字体（面板 / 桌面 / 全屏共用）。
    std::wstring lyricsFontFace = L"Microsoft YaHei UI";
    bool lyricsFullscreen = false;
    COLORREF lyricsColor = RGB(255, 0, 0);
    // 三种歌词的字号独立调节：面板歌词、全屏歌词（桌面歌词在 desktopLyrics.fontSize）。
    int panelLyricsFontSize = 16;
    int fullscreenLyricsFontSize = 28;
    // 面板歌词用 lyricsColor，桌面歌词用 desktopLyrics.color，全屏歌词独立。
    COLORREF fullscreenLyricsColor = RGB(255, 0, 0);
    // 面板 / 全屏歌词三色渐变的中间色、终点色。
    COLORREF lyricsColor2 = RGB(128, 128, 128);
    COLORREF lyricsColor3 = RGB(255, 0, 128);
    COLORREF fullscreenLyricsColor2 = RGB(128, 128, 128);
    COLORREF fullscreenLyricsColor3 = RGB(255, 0, 128);
};

// 当前进程是否运行在 MSIX / Store 包内。
bool IsStorePackage();

class SettingsStore {
public:
    SettingsStore();

    AppSettings Load() const;
    AppSettings LoadDefaults() const;
    void Save(const AppSettings& settings) const;
    const std::wstring& Path() const noexcept;

private:
    AppSettings LoadFrom(const std::wstring& filePath) const;

    std::wstring path_;
};

} // namespace lockking
