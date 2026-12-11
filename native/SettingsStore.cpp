#include "SettingsStore.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cwctype>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <locale>
#include <optional>
#include <sstream>
#include <vector>

namespace lockking {

bool IsStorePackage();

namespace {

constexpr wchar_t PlayerSection[] = L"Player";
constexpr wchar_t PlaylistSection[] = L"Playlist";

std::wstring LocalAppDataPath() {
    const DWORD required = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (required > 0) {
        std::vector<wchar_t> buffer(required);
        const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer.data(), required);
        if (length > 0 && length < required) {
            return std::wstring(buffer.data(), length);
        }
    }
    wchar_t path[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, path))) {
        return path;
    }
    return {};
}

bool SameText(const std::wstring& left, const std::wstring& right) {
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
}

bool IsBlank(const std::wstring& value) {
    return std::all_of(value.begin(), value.end(), [](wchar_t character) {
        return std::iswspace(character) != 0;
    });
}

std::wstring ReadString(const std::wstring& filePath, const wchar_t* section, const wchar_t* key,
    const wchar_t* defaultValue = L"") {
    std::vector<wchar_t> buffer(256);
    for (;;) {
        const DWORD length = GetPrivateProfileStringW(section, key, defaultValue, buffer.data(),
            static_cast<DWORD>(buffer.size()), filePath.c_str());
        if (length < buffer.size() - 1) {
            return std::wstring(buffer.data(), length);
        }
        if (buffer.size() >= 65536) {
            return defaultValue;
        }
        buffer.resize((std::min)(buffer.size() * 2, static_cast<std::size_t>(65536)));
    }
}

bool TryParseInt(const std::wstring& text, int& result) {
    if (text.empty()) {
        return false;
    }
    wchar_t* end = nullptr;
    errno = 0;
    const long value = std::wcstol(text.c_str(), &end, 10);
    if (end == text.c_str() || errno == ERANGE || value < INT_MIN || value > INT_MAX) {
        return false;
    }
    while (*end != L'\0') {
        if (std::iswspace(*end) == 0) {
            return false;
        }
        ++end;
    }
    result = static_cast<int>(value);
    return true;
}

int ReadInt(const std::wstring& filePath, const wchar_t* section, const wchar_t* key, int defaultValue) {
    const std::wstring fallback = std::to_wstring(defaultValue);
    const std::wstring text = ReadString(filePath, section, key, fallback.c_str());
    int value = 0;
    return TryParseInt(text, value) ? value : defaultValue;
}

std::optional<int> ReadOptionalInt(const std::wstring& filePath, const wchar_t* section, const wchar_t* key) {
    const std::wstring text = ReadString(filePath, section, key);
    int value = 0;
    if (TryParseInt(text, value)) {
        return value;
    }
    return std::nullopt;
}

float NormalizeGain(float gain) {
    if (!std::isfinite(gain)) {
        return 0.0f;
    }
    return std::clamp(gain, -12.0f, 12.0f);
}

float ParseGain(const std::wstring& text) {
    std::wistringstream stream(text);
    stream.imbue(std::locale::classic());
    float gain = 0.0f;
    if (!(stream >> gain)) {
        return 0.0f;
    }
    stream >> std::ws;
    if (!stream.eof()) {
        return 0.0f;
    }
    return NormalizeGain(gain);
}

std::wstring FormatGain(float gain) {
    std::wostringstream stream;
    stream.imbue(std::locale::classic());
    stream << std::setprecision(std::numeric_limits<float>::max_digits10) << NormalizeGain(gain);
    return stream.str();
}

std::optional<SavedWindowBounds> ReadWindowBounds(const std::wstring& filePath, const wchar_t* section,
    int minWidth = 270, int minHeight = 168) {
    if (ReadInt(filePath, section, L"Saved", 0) == 0) {
        return std::nullopt;
    }
    SavedWindowBounds bounds;
    bounds.x = ReadInt(filePath, section, L"X", 0);
    bounds.y = ReadInt(filePath, section, L"Y", 0);
    bounds.width = std::clamp(ReadInt(filePath, section, L"Width", minWidth), minWidth, 7680);
    bounds.height = std::clamp(ReadInt(filePath, section, L"Height", minHeight), minHeight, 4320);
    bounds.visible = ReadInt(filePath, section, L"Visible", 0) != 0;
    bounds.attached = ReadInt(filePath, section, L"Attached", 0) != 0;
    bounds.offsetX = ReadInt(filePath, section, L"OffsetX", 0);
    bounds.offsetY = ReadInt(filePath, section, L"OffsetY", 0);
    return bounds;
}

} // namespace

bool IsStorePackage() {
    // Windows 7 没有此 API，因此动态解析，避免影响普通安装版启动。
    using GetCurrentPackageFullName = LONG(WINAPI*)(UINT32*, PWSTR);
    const HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    const auto getPackageFullName = kernel32 != nullptr ?
        reinterpret_cast<GetCurrentPackageFullName>(GetProcAddress(
            kernel32, "GetCurrentPackageFullName")) : nullptr;
    if (getPackageFullName == nullptr) {
        return false;
    }
    UINT32 length = 0;
    return getPackageFullName(&length, nullptr) == ERROR_INSUFFICIENT_BUFFER;
}

SettingsStore::SettingsStore() {
    std::wstring legacyDirectory = LocalAppDataPath();
    if (!legacyDirectory.empty() && legacyDirectory.back() != L'\\' && legacyDirectory.back() != L'/') {
        legacyDirectory.push_back(L'\\');
    }
    const std::wstring legacyPath = legacyDirectory + L"LockKingPlayerNative\\settings.ini";

#ifdef LOCKKING_CORE_STATIC
    path_ = legacyPath;
#else
    // MSIX 安装目录只读，Store 版使用可写的应用数据目录。
    if (IsStorePackage()) {
        path_ = legacyPath;
        return;
    }
    // 普通安装版配置保存在外壳 EXE 所在目录；绿色版仍使用原配置目录。
    wchar_t executablePath[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, executablePath, MAX_PATH);
    if (length > 0 && length < MAX_PATH) {
        std::wstring directory(executablePath, length);
        const std::size_t separator = directory.find_last_of(L"\\/");
        if (separator != std::wstring::npos) {
            directory.erase(separator);
            path_ = directory + L"\\settings.ini";
            if (GetFileAttributesW(path_.c_str()) == INVALID_FILE_ATTRIBUTES) {
                CopyFileW(legacyPath.c_str(), path_.c_str(), TRUE);
            }
            return;
        }
    }
    path_ = legacyPath;
#endif
}

AppSettings SettingsStore::Load() const {
    if (GetFileAttributesW(path_.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return AppSettings{};
    }
    return LoadFrom(path_);
}

AppSettings SettingsStore::LoadDefaults() const {
    return AppSettings{};
}

AppSettings SettingsStore::LoadFrom(const std::wstring& filePath) const {
    try {
        AppSettings settings;
        const std::wstring skin = ReadString(filePath, PlayerSection, L"Skin",
            settings.skinName.c_str());
        settings.skinName = IsBlank(skin) ? L"经典界面" : skin;
        settings.volume = std::clamp(ReadInt(filePath, PlayerSection, L"Volume", settings.volume), 0, 100);
        settings.isMuted = ReadInt(filePath, PlayerSection, L"IsMuted", 0) != 0;
        settings.fadeEnabled = ReadInt(filePath, PlayerSection, L"FadeEnabled", 0) != 0;
        // 新版本使用毫秒；旧配置的 FadeSeconds（1~10 秒）自动换算。
        const int legacyFadeSeconds = ReadInt(filePath, PlayerSection, L"FadeSeconds", -1);
        const int fadeDefault = legacyFadeSeconds >= 0 ? legacyFadeSeconds * 1000 : 1000;
        settings.fadeDurationMs = std::clamp(
            ReadInt(filePath, PlayerSection, L"FadeMilliseconds", fadeDefault), 0, 2000);
        settings.autoPlayOnStartup =
            ReadInt(filePath, PlayerSection, L"AutoPlayOnStartup", 0) != 0;
        const int mode = ReadInt(filePath, PlayerSection, L"PlaybackMode",
            static_cast<int>(PlaybackMode::RepeatAll));
        settings.playbackMode = mode >= static_cast<int>(PlaybackMode::Sequential) &&
            mode <= static_cast<int>(PlaybackMode::Shuffle) ? static_cast<PlaybackMode>(mode) :
            PlaybackMode::RepeatAll;
        settings.windowX = ReadOptionalInt(filePath, PlayerSection, L"WindowX");
        settings.windowY = ReadOptionalInt(filePath, PlayerSection, L"WindowY");
        const bool useCompactDefaults = ReadInt(filePath, PlayerSection, L"CompactLayout", 0) < 2;
        settings.windowWidth = useCompactDefaults ? 270 :
            std::clamp(ReadInt(filePath, PlayerSection, L"WindowWidth", 270), 270, 3840);
        settings.windowHeight = useCompactDefaults ? 168 :
            std::clamp(ReadInt(filePath, PlayerSection, L"WindowHeight", 168), 168, 2160);
        settings.miniMode = ReadInt(filePath, PlayerSection, L"MiniMode", 0) != 0;
        settings.miniWindowX = ReadOptionalInt(filePath, PlayerSection, L"MiniWindowX");
        settings.miniWindowY = ReadOptionalInt(filePath, PlayerSection, L"MiniWindowY");
        settings.miniLyricsWidth = std::clamp(ReadInt(filePath, PlayerSection, L"MiniLyricsWidth", 200), 200, 7680);
        settings.miniLyricsWindow = ReadWindowBounds(filePath, L"MiniLyricsWindow", 200, 25);
        if (settings.miniLyricsWindow) {
            settings.miniLyricsWidth = settings.miniLyricsWindow->width;
        }
        settings.lyricsWindow = ReadWindowBounds(filePath, L"LyricsWindow");
        settings.playlistWindow = ReadWindowBounds(filePath, L"PlaylistWindow");
        settings.equalizerWindow = ReadWindowBounds(filePath, L"EqualizerWindow");
        settings.alwaysOnTop = ReadInt(filePath, PlayerSection, L"AlwaysOnTop", 0) != 0;
        settings.equalizerEnabled = ReadInt(filePath, PlayerSection, L"EqEnabled", 0) != 0;
        settings.trackInfoPopup = ReadInt(filePath, PlayerSection, L"TrackInfoPopup", 1) != 0;
        settings.playlistSortColumn = std::clamp(
            ReadInt(filePath, PlayerSection, L"PlaylistSortColumn", 0), 0, 4);
        settings.playlistSortAscending =
            ReadInt(filePath, PlayerSection, L"PlaylistSortAscending", 1) != 0;
        for (std::size_t index = 0; index < settings.equalizerGains.size(); ++index) {
            const std::wstring key = L"EqGain" + std::to_wstring(index);
            settings.equalizerGains[index] = ParseGain(ReadString(filePath, PlayerSection, key.c_str(), L"0"));
        }

        // 旧版本默认关闭自动更新；升级后首次加载强制开启一次，之后尊重用户勾选。
        const bool mediaAutoUpdateMigrated =
            ReadInt(filePath, L"MediaLibrary", L"AutoUpdateDefaultOn", 0) != 0;
        settings.mediaLibraryAutoUpdate = mediaAutoUpdateMigrated
            ? ReadInt(filePath, L"MediaLibrary", L"AutoUpdate", 1) != 0
            : true;
        const int mlCount = std::clamp(ReadInt(filePath, L"MediaLibrary", L"Count", 0), 0, 256);
        for (int index = 0; index < mlCount; ++index) {
            const std::wstring folder = ReadString(filePath, L"MediaLibrary",
                (L"Folder" + std::to_wstring(index)).c_str());
            if (!IsBlank(folder)) {
                settings.mediaLibraryFolders.push_back(folder);
            }
        }

        settings.desktopLyrics.visible = ReadInt(filePath, L"DesktopLyrics", L"Visible", 0) != 0;
        settings.desktopLyrics.x = ReadInt(filePath, L"DesktopLyrics", L"X", 100);
        settings.desktopLyrics.y = ReadInt(filePath, L"DesktopLyrics", L"Y", 100);
        settings.desktopLyrics.width = std::max(80, ReadInt(filePath, L"DesktopLyrics", L"Width", 320));
        settings.desktopLyrics.locked = ReadInt(filePath, L"DesktopLyrics", L"Locked", 0) != 0;
        settings.desktopLyrics.fontSize = std::clamp(
            ReadInt(filePath, L"DesktopLyrics", L"FontSize", 28), 12, 72);
        settings.desktopLyrics.color = static_cast<COLORREF>(ReadInt(filePath, L"DesktopLyrics", L"Color",
            static_cast<int>(RGB(255, 255, 255))));
        settings.desktopLyrics.color2 = static_cast<COLORREF>(ReadInt(filePath, L"DesktopLyrics", L"Color2",
            static_cast<int>(settings.desktopLyrics.color)));
        settings.desktopLyrics.color3 = static_cast<COLORREF>(ReadInt(filePath, L"DesktopLyrics", L"Color3",
            static_cast<int>(settings.desktopLyrics.color)));
        settings.lyricsAutoFit = ReadInt(filePath, L"Lyrics", L"AutoFit", 1) != 0;
        settings.lyricsKaraoke = ReadInt(filePath, L"Lyrics", L"Karaoke", 0) != 0;
        settings.lyricsSingleLine = ReadInt(filePath, L"Lyrics", L"SingleLine", 0) != 0;
        settings.lyricsLineSpacing = std::clamp(
            ReadInt(filePath, L"Lyrics", L"LineSpacing", 0), 0, 16);
        settings.lyricsPaddingX = std::clamp(
            ReadInt(filePath, L"Lyrics", L"PaddingX", 10), 0, 300);
        settings.lyricsFontFace =
            ReadString(filePath, L"Lyrics", L"FontFace", L"Microsoft YaHei UI");
        settings.lyricsFullscreen = ReadInt(filePath, L"Lyrics", L"Fullscreen", 0) != 0;
        settings.lyricsColor = static_cast<COLORREF>(ReadInt(filePath, L"Lyrics", L"Color",
            static_cast<int>(RGB(225, 249, 255))));
        settings.panelLyricsFontSize = std::clamp(ReadInt(filePath, L"Lyrics", L"PanelFontSize", 16), 12, 28);
        settings.fullscreenLyricsFontSize = std::clamp(ReadInt(filePath, L"Lyrics", L"FullscreenFontSize", 28), 12, 48);
        settings.fullscreenLyricsColor = static_cast<COLORREF>(ReadInt(filePath, L"Lyrics", L"FullscreenColor",
            static_cast<int>(RGB(225, 249, 255))));
        settings.lyricsColor2 = static_cast<COLORREF>(ReadInt(filePath, L"Lyrics", L"Color2",
            static_cast<int>(settings.lyricsColor)));
        settings.lyricsColor3 = static_cast<COLORREF>(ReadInt(filePath, L"Lyrics", L"Color3",
            static_cast<int>(settings.lyricsColor)));
        settings.fullscreenLyricsColor2 = static_cast<COLORREF>(ReadInt(filePath, L"Lyrics", L"FullscreenColor2",
            static_cast<int>(settings.fullscreenLyricsColor)));
        settings.fullscreenLyricsColor3 = static_cast<COLORREF>(ReadInt(filePath, L"Lyrics", L"FullscreenColor3",
            static_cast<int>(settings.fullscreenLyricsColor)));

        settings.currentTrackPath = ReadString(filePath, PlaylistSection, L"CurrentTrackPath");
        const int count = ReadInt(filePath, PlaylistSection, L"Count", 0);
        for (int index = 0; index < count; ++index) {
            const std::wstring key = L"Track" + std::to_wstring(index);
            const std::wstring path = ReadString(filePath, PlaylistSection, key.c_str());
            if (IsBlank(path) || !Playlist::IsSupported(path)) {
                continue;
            }
            const bool duplicate = std::any_of(settings.playlist.begin(), settings.playlist.end(),
                [&path](const std::wstring& existing) {
                    return SameText(existing, path);
                });
            if (!duplicate) {
                settings.playlist.push_back(path);
            }
        }
        const bool hasCurrent = !settings.currentTrackPath.empty() &&
            std::any_of(settings.playlist.begin(), settings.playlist.end(),
                [&settings](const std::wstring& path) {
                    return SameText(path, settings.currentTrackPath);
                });
        if (!hasCurrent) {
            settings.currentTrackPath.clear();
        }

        const int playlistCount = std::clamp(ReadInt(filePath, L"Playlists", L"Count", 0), 0, 128);
        for (int index = 0; index < playlistCount; ++index) {
            const std::wstring section = L"Playlist." + std::to_wstring(index);
            SavedPlaylist saved;
            saved.name = ReadString(filePath, section.c_str(), L"Name");
            if (saved.name.empty()) {
                saved.name = index == 0 ? L"默认列表" : L"新列表" + std::to_wstring(index + 1);
            }
            saved.currentTrackPath = ReadString(filePath, section.c_str(), L"CurrentTrackPath");
            const int trackCount = ReadInt(filePath, section.c_str(), L"Count", 0);
            for (int trackIndex = 0; trackIndex < trackCount; ++trackIndex) {
                const std::wstring key = L"Track" + std::to_wstring(trackIndex);
                const std::wstring path = ReadString(filePath, section.c_str(), key.c_str());
                if (IsBlank(path) || !Playlist::IsSupported(path)) {
                    continue;
                }
                const bool duplicate = std::any_of(saved.tracks.begin(), saved.tracks.end(),
                    [&path](const std::wstring& existing) { return SameText(existing, path); });
                if (!duplicate) {
                    saved.tracks.push_back(path);
                }
            }
            const bool hasSavedCurrent = !saved.currentTrackPath.empty() &&
                std::any_of(saved.tracks.begin(), saved.tracks.end(), [&saved](const std::wstring& path) {
                    return SameText(path, saved.currentTrackPath);
                });
            if (!hasSavedCurrent) {
                saved.currentTrackPath.clear();
            }
            settings.playlists.push_back(std::move(saved));
        }
        if (settings.playlists.empty()) {
            settings.playlists.push_back(SavedPlaylist{ L"默认列表", settings.playlist, settings.currentTrackPath });
        }
        settings.currentPlaylistIndex = std::clamp(ReadInt(filePath, L"Playlists", L"Current", 0),
            0, static_cast<int>(settings.playlists.size()) - 1);
        const SavedPlaylist& active = settings.playlists[static_cast<std::size_t>(settings.currentPlaylistIndex)];
        settings.playlist = active.tracks;
        settings.currentTrackPath = active.currentTrackPath;
        return settings;
    } catch (...) {
        return AppSettings{};
    }
}

void SettingsStore::Save(const AppSettings& settings) const {
    try {
        const std::size_t separator = path_.find_last_of(L"\\/");
        if (separator != std::wstring::npos) {
            const std::wstring directory = path_.substr(0, separator);
            if (!CreateDirectoryW(directory.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
                return;
            }
        }

        // 一次性在内存里拼好整个 INI 再写盘，避免逐项写盘导致保存/关闭卡顿。
        std::wstring text;
        text.reserve(4096 + settings.playlist.size() * 48);
        const auto appendSection = [&text](const std::wstring& name) {
            text += L"[";
            text += name;
            text += L"]\r\n";
        };
        const auto appendValue = [&text](const std::wstring& key, const std::wstring& value) {
            text += key;
            text += L"=";
            text += value;
            text += L"\r\n";
        };
        const auto appendInt = [&appendValue](const std::wstring& key, int value) {
            appendValue(key, std::to_wstring(value));
        };
        const auto appendOptionalInt = [&appendInt](const std::wstring& key, const std::optional<int>& value) {
            if (value) {
                appendInt(key, *value);
            }
        };
        const auto appendBounds = [&appendSection, &appendInt](const std::wstring& section,
            const std::optional<SavedWindowBounds>& bounds) {
            if (!bounds) {
                return;
            }
            appendSection(section);
            appendInt(L"Saved", 1);
            appendInt(L"X", bounds->x);
            appendInt(L"Y", bounds->y);
            appendInt(L"Width", bounds->width);
            appendInt(L"Height", bounds->height);
            appendInt(L"Visible", bounds->visible ? 1 : 0);
            appendInt(L"Attached", bounds->attached ? 1 : 0);
            appendInt(L"OffsetX", bounds->offsetX);
            appendInt(L"OffsetY", bounds->offsetY);
        };

        appendSection(PlayerSection);
        appendValue(L"Skin", settings.skinName);
        appendInt(L"Volume", settings.volume);
        appendInt(L"IsMuted", settings.isMuted ? 1 : 0);
        appendInt(L"FadeEnabled", settings.fadeEnabled ? 1 : 0);
        appendInt(L"FadeMilliseconds", settings.fadeDurationMs);
        appendInt(L"AutoPlayOnStartup", settings.autoPlayOnStartup ? 1 : 0);
        appendInt(L"PlaybackMode", static_cast<int>(settings.playbackMode));
        appendOptionalInt(L"WindowX", settings.windowX);
        appendOptionalInt(L"WindowY", settings.windowY);
        appendInt(L"WindowWidth", settings.windowWidth);
        appendInt(L"WindowHeight", settings.windowHeight);
        appendInt(L"CompactLayout", 2);
        appendInt(L"MiniMode", settings.miniMode ? 1 : 0);
        appendOptionalInt(L"MiniWindowX", settings.miniWindowX);
        appendOptionalInt(L"MiniWindowY", settings.miniWindowY);
        appendInt(L"MiniLyricsWidth", settings.miniLyricsWidth);
        appendInt(L"AlwaysOnTop", settings.alwaysOnTop ? 1 : 0);
        appendInt(L"EqEnabled", settings.equalizerEnabled ? 1 : 0);
        appendInt(L"TrackInfoPopup", settings.trackInfoPopup ? 1 : 0);
        appendInt(L"PlaylistSortColumn", settings.playlistSortColumn);
        appendInt(L"PlaylistSortAscending", settings.playlistSortAscending ? 1 : 0);
        for (std::size_t index = 0; index < settings.equalizerGains.size(); ++index) {
            appendValue(L"EqGain" + std::to_wstring(index), FormatGain(settings.equalizerGains[index]));
        }
        appendBounds(L"MiniLyricsWindow", settings.miniLyricsWindow);
        appendBounds(L"LyricsWindow", settings.lyricsWindow);
        appendBounds(L"PlaylistWindow", settings.playlistWindow);
        appendBounds(L"EqualizerWindow", settings.equalizerWindow);

        appendSection(L"MediaLibrary");
        appendInt(L"AutoUpdate", settings.mediaLibraryAutoUpdate ? 1 : 0);
        appendInt(L"AutoUpdateDefaultOn", 1);
        appendInt(L"Count", static_cast<int>(settings.mediaLibraryFolders.size()));
        for (std::size_t index = 0; index < settings.mediaLibraryFolders.size(); ++index) {
            appendValue(L"Folder" + std::to_wstring(index), settings.mediaLibraryFolders[index]);
        }

        appendSection(L"DesktopLyrics");
        appendInt(L"Visible", settings.desktopLyrics.visible ? 1 : 0);
        appendInt(L"X", settings.desktopLyrics.x);
        appendInt(L"Y", settings.desktopLyrics.y);
        appendInt(L"Width", settings.desktopLyrics.width);
        appendInt(L"Locked", settings.desktopLyrics.locked ? 1 : 0);
        appendInt(L"FontSize", settings.desktopLyrics.fontSize);
        appendInt(L"Color", static_cast<int>(settings.desktopLyrics.color));
        appendInt(L"Color2", static_cast<int>(settings.desktopLyrics.color2));
        appendInt(L"Color3", static_cast<int>(settings.desktopLyrics.color3));
        appendSection(L"Lyrics");
        appendInt(L"AutoFit", settings.lyricsAutoFit ? 1 : 0);
        appendInt(L"Karaoke", settings.lyricsKaraoke ? 1 : 0);
        appendInt(L"SingleLine", settings.lyricsSingleLine ? 1 : 0);
        appendInt(L"LineSpacing", settings.lyricsLineSpacing);
        appendInt(L"PaddingX", settings.lyricsPaddingX);
        appendValue(L"FontFace", settings.lyricsFontFace);
        appendInt(L"Fullscreen", settings.lyricsFullscreen ? 1 : 0);
        appendInt(L"Color", static_cast<int>(settings.lyricsColor));
        appendInt(L"Color2", static_cast<int>(settings.lyricsColor2));
        appendInt(L"Color3", static_cast<int>(settings.lyricsColor3));
        appendInt(L"PanelFontSize", settings.panelLyricsFontSize);
        appendInt(L"FullscreenFontSize", settings.fullscreenLyricsFontSize);
        appendInt(L"FullscreenColor", static_cast<int>(settings.fullscreenLyricsColor));
        appendInt(L"FullscreenColor2", static_cast<int>(settings.fullscreenLyricsColor2));
        appendInt(L"FullscreenColor3", static_cast<int>(settings.fullscreenLyricsColor3));

        appendSection(PlaylistSection);
        appendValue(L"CurrentTrackPath", settings.currentTrackPath);
        appendValue(L"Count", std::to_wstring(settings.playlist.size()));
        for (std::size_t index = 0; index < settings.playlist.size(); ++index) {
            appendValue(L"Track" + std::to_wstring(index), settings.playlist[index]);
        }

        appendSection(L"Playlists");
        appendInt(L"Count", static_cast<int>(settings.playlists.size()));
        appendInt(L"Current", settings.currentPlaylistIndex);
        for (std::size_t index = 0; index < settings.playlists.size(); ++index) {
            const SavedPlaylist& saved = settings.playlists[index];
            const std::wstring section = L"Playlist." + std::to_wstring(index);
            appendSection(section);
            appendValue(L"Name", saved.name);
            appendValue(L"CurrentTrackPath", saved.currentTrackPath);
            appendValue(L"Count", std::to_wstring(saved.tracks.size()));
            for (std::size_t trackIndex = 0; trackIndex < saved.tracks.size(); ++trackIndex) {
                appendValue(L"Track" + std::to_wstring(trackIndex), saved.tracks[trackIndex]);
            }
        }

        // 先写当前调用方专有的临时文件再原子替换，避免多实例争用或中途失败截断原配置。
        const std::wstring tempPath = path_ + L"." + std::to_wstring(GetCurrentProcessId()) +
            L"." + std::to_wstring(GetCurrentThreadId()) + L".tmp";
        HANDLE file = CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return;
        }
        const auto writeAll = [&file](const void* data, DWORD size) {
            const auto* bytes = static_cast<const unsigned char*>(data);
            DWORD total = 0;
            while (total < size) {
                DWORD written = 0;
                if (!WriteFile(file, bytes + total, size - total, &written, nullptr) || written == 0) {
                    return false;
                }
                total += written;
            }
            return true;
        };
        const unsigned char bom[] = { 0xff, 0xfe };
        bool ok = writeAll(bom, sizeof(bom));
        if (ok && !text.empty()) {
            ok = writeAll(text.data(), static_cast<DWORD>(text.size() * sizeof(wchar_t)));
        }
        if (ok) {
            ok = FlushFileBuffers(file) != 0;
        }
        CloseHandle(file);
        if (!ok) {
            DeleteFileW(tempPath.c_str());
            return;
        }
        if (!MoveFileExW(tempPath.c_str(), path_.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(tempPath.c_str());
        }
    } catch (...) {
        // 配置写入失败不影响播放器退出。
    }
}

const std::wstring& SettingsStore::Path() const noexcept {
    return path_;
}

} // namespace lockking
