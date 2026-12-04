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

void WriteString(const std::wstring& filePath, const wchar_t* section, const wchar_t* key,
    const std::wstring& value) {
    WritePrivateProfileStringW(section, key, value.c_str(), filePath.c_str());
}

void WriteInt(const std::wstring& filePath, const wchar_t* section, const wchar_t* key, int value) {
    WriteString(filePath, section, key, std::to_wstring(value));
}

void WriteOptionalInt(const std::wstring& filePath, const wchar_t* section, const wchar_t* key,
    const std::optional<int>& value) {
    if (value) {
        WriteInt(filePath, section, key, *value);
    } else {
        WritePrivateProfileStringW(section, key, nullptr, filePath.c_str());
    }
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

void WriteWindowBounds(const std::wstring& filePath, const wchar_t* section,
    const std::optional<SavedWindowBounds>& bounds) {
    if (!bounds) {
        WritePrivateProfileStringW(section, nullptr, nullptr, filePath.c_str());
        return;
    }
    WriteInt(filePath, section, L"Saved", 1);
    WriteInt(filePath, section, L"X", bounds->x);
    WriteInt(filePath, section, L"Y", bounds->y);
    WriteInt(filePath, section, L"Width", bounds->width);
    WriteInt(filePath, section, L"Height", bounds->height);
    WriteInt(filePath, section, L"Visible", bounds->visible ? 1 : 0);
    WriteInt(filePath, section, L"Attached", bounds->attached ? 1 : 0);
    WriteInt(filePath, section, L"OffsetX", bounds->offsetX);
    WriteInt(filePath, section, L"OffsetY", bounds->offsetY);
}

bool EnsureUnicodeFile(const std::wstring& filePath) {
    HANDLE file = CreateFileW(filePath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size{};
    bool succeeded = GetFileSizeEx(file, &size) != 0;
    if (succeeded && size.QuadPart == 0) {
        const unsigned char bom[] = { 0xff, 0xfe };
        DWORD written = 0;
        succeeded = WriteFile(file, bom, sizeof(bom), &written, nullptr) != 0 && written == sizeof(bom);
    }
    CloseHandle(file);
    return succeeded;
}

} // namespace

SettingsStore::SettingsStore() {
    std::wstring directory = LocalAppDataPath();
    if (!directory.empty() && directory.back() != L'\\' && directory.back() != L'/') {
        directory.push_back(L'\\');
    }
    path_ = directory + L"LockKingPlayerNative\\settings.ini";
}

AppSettings SettingsStore::Load() const {
    try {
        AppSettings settings;
        settings.volume = std::clamp(ReadInt(path_, PlayerSection, L"Volume", settings.volume), 0, 100);
        settings.isMuted = ReadInt(path_, PlayerSection, L"IsMuted", 0) != 0;
        const int mode = ReadInt(path_, PlayerSection, L"PlaybackMode",
            static_cast<int>(PlaybackMode::RepeatAll));
        settings.playbackMode = mode >= static_cast<int>(PlaybackMode::Sequential) &&
            mode <= static_cast<int>(PlaybackMode::Shuffle) ? static_cast<PlaybackMode>(mode) :
            PlaybackMode::RepeatAll;
        settings.windowX = ReadOptionalInt(path_, PlayerSection, L"WindowX");
        settings.windowY = ReadOptionalInt(path_, PlayerSection, L"WindowY");
        const bool useCompactDefaults = ReadInt(path_, PlayerSection, L"CompactLayout", 0) < 2;
        settings.windowWidth = useCompactDefaults ? 270 :
            std::clamp(ReadInt(path_, PlayerSection, L"WindowWidth", 270), 270, 3840);
        settings.windowHeight = useCompactDefaults ? 168 :
            std::clamp(ReadInt(path_, PlayerSection, L"WindowHeight", 168), 168, 2160);
        settings.miniMode = ReadInt(path_, PlayerSection, L"MiniMode", 0) != 0;
        settings.miniWindowX = ReadOptionalInt(path_, PlayerSection, L"MiniWindowX");
        settings.miniWindowY = ReadOptionalInt(path_, PlayerSection, L"MiniWindowY");
        settings.miniLyricsWidth = std::clamp(ReadInt(path_, PlayerSection, L"MiniLyricsWidth", 200), 200, 7680);
        settings.miniLyricsWindow = ReadWindowBounds(path_, L"MiniLyricsWindow", 200, 25);
        if (settings.miniLyricsWindow) {
            settings.miniLyricsWidth = settings.miniLyricsWindow->width;
        }
        settings.lyricsWindow = ReadWindowBounds(path_, L"LyricsWindow");
        settings.playlistWindow = ReadWindowBounds(path_, L"PlaylistWindow");
        settings.equalizerWindow = ReadWindowBounds(path_, L"EqualizerWindow");
        settings.alwaysOnTop = ReadInt(path_, PlayerSection, L"AlwaysOnTop", 0) != 0;
        settings.equalizerEnabled = ReadInt(path_, PlayerSection, L"EqEnabled", 0) != 0;
        for (std::size_t index = 0; index < settings.equalizerGains.size(); ++index) {
            const std::wstring key = L"EqGain" + std::to_wstring(index);
            settings.equalizerGains[index] = ParseGain(ReadString(path_, PlayerSection, key.c_str(), L"0"));
        }

        settings.currentTrackPath = ReadString(path_, PlaylistSection, L"CurrentTrackPath");
        const int count = ReadInt(path_, PlaylistSection, L"Count", 0);
        for (int index = 0; index < count; ++index) {
            const std::wstring key = L"Track" + std::to_wstring(index);
            const std::wstring path = ReadString(path_, PlaylistSection, key.c_str());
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

        const int playlistCount = std::clamp(ReadInt(path_, L"Playlists", L"Count", 0), 0, 128);
        for (int index = 0; index < playlistCount; ++index) {
            const std::wstring section = L"Playlist." + std::to_wstring(index);
            SavedPlaylist saved;
            saved.name = ReadString(path_, section.c_str(), L"Name");
            if (saved.name.empty()) {
                saved.name = index == 0 ? L"默认列表" : L"新列表" + std::to_wstring(index + 1);
            }
            saved.currentTrackPath = ReadString(path_, section.c_str(), L"CurrentTrackPath");
            const int trackCount = ReadInt(path_, section.c_str(), L"Count", 0);
            for (int trackIndex = 0; trackIndex < trackCount; ++trackIndex) {
                const std::wstring key = L"Track" + std::to_wstring(trackIndex);
                const std::wstring path = ReadString(path_, section.c_str(), key.c_str());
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
        settings.currentPlaylistIndex = std::clamp(ReadInt(path_, L"Playlists", L"Current", 0),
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
        if (!EnsureUnicodeFile(path_)) {
            return;
        }

        WriteInt(path_, PlayerSection, L"Volume", settings.volume);
        WriteInt(path_, PlayerSection, L"IsMuted", settings.isMuted ? 1 : 0);
        WriteInt(path_, PlayerSection, L"PlaybackMode", static_cast<int>(settings.playbackMode));
        WriteOptionalInt(path_, PlayerSection, L"WindowX", settings.windowX);
        WriteOptionalInt(path_, PlayerSection, L"WindowY", settings.windowY);
        WriteInt(path_, PlayerSection, L"WindowWidth", settings.windowWidth);
        WriteInt(path_, PlayerSection, L"WindowHeight", settings.windowHeight);
        WriteInt(path_, PlayerSection, L"CompactLayout", 2);
        WriteInt(path_, PlayerSection, L"MiniMode", settings.miniMode ? 1 : 0);
        WriteOptionalInt(path_, PlayerSection, L"MiniWindowX", settings.miniWindowX);
        WriteOptionalInt(path_, PlayerSection, L"MiniWindowY", settings.miniWindowY);
        WriteInt(path_, PlayerSection, L"MiniLyricsWidth", settings.miniLyricsWidth);
        WriteWindowBounds(path_, L"MiniLyricsWindow", settings.miniLyricsWindow);
        WriteWindowBounds(path_, L"LyricsWindow", settings.lyricsWindow);
        WriteWindowBounds(path_, L"PlaylistWindow", settings.playlistWindow);
        WriteWindowBounds(path_, L"EqualizerWindow", settings.equalizerWindow);
        WriteInt(path_, PlayerSection, L"AlwaysOnTop", settings.alwaysOnTop ? 1 : 0);
        WriteInt(path_, PlayerSection, L"EqEnabled", settings.equalizerEnabled ? 1 : 0);
        for (std::size_t index = 0; index < settings.equalizerGains.size(); ++index) {
            const std::wstring key = L"EqGain" + std::to_wstring(index);
            WriteString(path_, PlayerSection, key.c_str(), FormatGain(settings.equalizerGains[index]));
        }

        WritePrivateProfileStringW(PlaylistSection, nullptr, nullptr, path_.c_str());
        WriteString(path_, PlaylistSection, L"CurrentTrackPath", settings.currentTrackPath);
        WriteString(path_, PlaylistSection, L"Count",
            std::to_wstring(static_cast<unsigned long long>(settings.playlist.size())));
        for (std::size_t index = 0; index < settings.playlist.size(); ++index) {
            const std::wstring key = L"Track" + std::to_wstring(index);
            WriteString(path_, PlaylistSection, key.c_str(), settings.playlist[index]);
        }

        const int previousCount = std::clamp(ReadInt(path_, L"Playlists", L"Count", 0), 0, 128);
        const int playlistCount = static_cast<int>(settings.playlists.size());
        WriteInt(path_, L"Playlists", L"Count", playlistCount);
        WriteInt(path_, L"Playlists", L"Current", settings.currentPlaylistIndex);
        for (int index = 0; index < std::max(previousCount, playlistCount); ++index) {
            const std::wstring section = L"Playlist." + std::to_wstring(index);
            if (index >= playlistCount) {
                WritePrivateProfileStringW(section.c_str(), nullptr, nullptr, path_.c_str());
                continue;
            }
            const SavedPlaylist& saved = settings.playlists[static_cast<std::size_t>(index)];
            WritePrivateProfileStringW(section.c_str(), nullptr, nullptr, path_.c_str());
            WriteString(path_, section.c_str(), L"Name", saved.name);
            WriteString(path_, section.c_str(), L"CurrentTrackPath", saved.currentTrackPath);
            WriteString(path_, section.c_str(), L"Count", std::to_wstring(saved.tracks.size()));
            for (std::size_t trackIndex = 0; trackIndex < saved.tracks.size(); ++trackIndex) {
                const std::wstring key = L"Track" + std::to_wstring(trackIndex);
                WriteString(path_, section.c_str(), key.c_str(), saved.tracks[trackIndex]);
            }
        }
    } catch (...) {
        // 配置写入失败不影响播放器退出。
    }
}

const std::wstring& SettingsStore::Path() const noexcept {
    return path_;
}

} // namespace lockking
