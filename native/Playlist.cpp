#include "Playlist.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <algorithm>
#include <cstdlib>
#include <cwctype>
#include <iterator>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <utility>

namespace lockking {
namespace {

constexpr const wchar_t* SupportedExtensions[] = {
    L".mp3", L".mp2", L".mp1", L".mpa", L".mpga", L".wav", L".wave",
    L".flac", L".wma", L".m4a", L".m4b", L".m4r", L".aac",
    L".aif", L".aiff", L".aifc", L".ogg", L".oga", L".opus", L".spx",
    L".ape", L".mac", L".wv", L".tta", L".tak", L".alac",
    L".ac3", L".ec3", L".dts", L".dtshd", L".amr", L".awb",
    L".au", L".snd", L".voc", L".ra", L".ram", L".rm", L".rma",
    L".mpc", L".mpp", L".mp+", L".mid", L".midi", L".rmi",
    L".dsf", L".dff", L".mp4", L".3gp", L".3g2",
    L".avi", L".mkv", L".mov", L".wmv", L".mpg", L".mpeg", L".m4v",
    L".ts", L".m2ts", L".vob", L".webm", L".flv", L".rmvb", L".asf", L".ogv"
};

bool IsBlank(const std::wstring& value) {
    return std::all_of(value.begin(), value.end(), [](wchar_t character) {
        return std::iswspace(character) != 0;
    });
}

int CompareNoCase(const std::wstring& left, const std::wstring& right) {
    const int result = CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE);
    if (result == CSTR_LESS_THAN) {
        return -1;
    }
    if (result == CSTR_GREATER_THAN) {
        return 1;
    }
    if (result == CSTR_EQUAL) {
        return 0;
    }
    return left.compare(right);
}

std::size_t ExtensionPosition(const std::wstring& path) {
    const std::size_t separator = path.find_last_of(L"\\/");
    const std::size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || dot + 1 >= path.size() ||
        (separator != std::wstring::npos && dot < separator + 1)) {
        return std::wstring::npos;
    }
    return dot;
}

bool GetFullPath(const std::wstring& path, std::wstring& fullPath) {
    DWORD bufferSize = MAX_PATH;
    for (;;) {
        std::vector<wchar_t> buffer(bufferSize);
        const DWORD length = GetFullPathNameW(path.c_str(), bufferSize, buffer.data(), nullptr);
        if (length == 0) {
            return false;
        }
        if (length < bufferSize) {
            fullPath.assign(buffer.data(), length);
            return true;
        }
        bufferSize = length + 1;
    }
}

std::mt19937& RandomEngine() {
    static thread_local std::mt19937 engine(std::random_device{}());
    return engine;
}

std::wstring FileExtension(const std::wstring& path) {
    const std::size_t separator = path.find_last_of(L"\\/");
    const std::size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || dot + 1 >= path.size() ||
        (separator != std::wstring::npos && dot < separator)) {
        return {};
    }
    return path.substr(dot);
}

std::wstring DisplayTitle(const AudioTrack& track) {
    return track.metadataLoaded && !track.title.empty() ? track.title : track.DisplayName();
}

std::wstring ArtistName(const AudioTrack& track) {
    return track.artist.empty() ? L"未知歌手" : track.artist;
}

std::wstring AlbumName(const AudioTrack& track) {
    return track.album.empty() ? L"未知专辑" : track.album;
}

bool StartsWith(const std::wstring& value, const wchar_t* prefix) {
    const std::size_t length = wcslen(prefix);
    return value.size() >= length && value.compare(0, length, prefix) == 0;
}

std::wstring Trim(const std::wstring& value) {
    std::size_t begin = 0;
    std::size_t end = value.size();
    while (begin < end && std::iswspace(value[begin])) {
        ++begin;
    }
    while (end > begin && std::iswspace(value[end - 1])) {
        --end;
    }
    return value.substr(begin, end - begin);
}

bool AllDigits(const std::wstring& value) {
    return !value.empty() && std::all_of(value.begin(), value.end(), [](wchar_t c) {
        return c >= L'0' && c <= L'9';
    });
}

bool ReadAllBytes(const std::wstring& path, std::string& bytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > (64LL * 1024 * 1024)) {
        CloseHandle(file);
        return false;
    }
    bytes.resize(static_cast<std::size_t>(size.QuadPart));
    DWORD read = 0;
    const bool ok = bytes.empty() || ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);
    if (!ok) {
        bytes.clear();
        return false;
    }
    bytes.resize(read);
    return true;
}

bool WriteAllBytes(const std::wstring& path, const std::string& bytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const bool ok = bytes.empty() || WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    CloseHandle(file);
    return ok;
}

std::wstring DecodeText(const std::string& bytes, bool preferUtf8) {
    std::string value = bytes;
    if (value.size() >= 3 && static_cast<unsigned char>(value[0]) == 0xEF &&
        static_cast<unsigned char>(value[1]) == 0xBB &&
        static_cast<unsigned char>(value[2]) == 0xBF) {
        value.erase(0, 3);
        preferUtf8 = true;
    } else if (value.size() >= 2 && static_cast<unsigned char>(value[0]) == 0xFF &&
        static_cast<unsigned char>(value[1]) == 0xFE) {
        value.erase(0, 2);
        return std::wstring(reinterpret_cast<const wchar_t*>(value.data()), value.size() / sizeof(wchar_t));
    } else if (value.size() >= 2 && static_cast<unsigned char>(value[0]) == 0xFE &&
        static_cast<unsigned char>(value[1]) == 0xFF) {
        std::wstring result(value.size() / 2, L'\0');
        for (std::size_t i = 0; i < result.size(); ++i) {
            result[i] = static_cast<wchar_t>(
                (static_cast<unsigned char>(value[i * 2]) << 8) |
                static_cast<unsigned char>(value[i * 2 + 1]));
        }
        return result;
    }
    const auto decode = [&value](UINT codePage, DWORD flags) -> std::wstring {
        const int length = MultiByteToWideChar(codePage, flags, value.data(),
            static_cast<int>(value.size()), nullptr, 0);
        if (length <= 0) {
            return {};
        }
        std::wstring result(static_cast<std::size_t>(length), L'\0');
        MultiByteToWideChar(codePage, flags, value.data(), static_cast<int>(value.size()),
            result.data(), length);
        return result;
    };
    if (preferUtf8) {
        std::wstring utf8 = decode(CP_UTF8, MB_ERR_INVALID_CHARS);
        if (!utf8.empty()) {
            return utf8;
        }
    }
    std::wstring ansi = decode(CP_ACP, 0);
    return ansi.empty() ? decode(CP_UTF8, 0) : ansi;
}

std::vector<std::wstring> SplitLines(const std::wstring& text) {
    std::vector<std::wstring> lines;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = text.find(L'\n', start);
        std::wstring line = text.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
        if (!line.empty() && line.back() == L'\r') {
            line.pop_back();
        }
        lines.push_back(line);
        if (end == std::wstring::npos) {
            break;
        }
        start = end + 1;
    }
    return lines;
}

std::wstring ResolveRelativePath(const std::wstring& baseFile, const std::wstring& value) {
    if (value.empty()) {
        return {};
    }
    if (PathIsURLW(value.c_str()) || PathIsUNCW(value.c_str()) ||
        (value.size() >= 2 && value[1] == L':')) {
        return value;
    }
    if (!PathIsRelativeW(value.c_str())) {
        return value;
    }
    const std::size_t separator = baseFile.find_last_of(L"\\/");
    const std::wstring directory = separator == std::wstring::npos ? L"." : baseFile.substr(0, separator);
    return directory + L"\\" + value;
}

std::string EncodeUtf8(const std::wstring& value) {
    const int length = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()),
        nullptr, 0, nullptr, nullptr);
    if (length <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()),
        result.data(), length, nullptr, nullptr);
    return result;
}

std::wstring SanitizeMeta(std::wstring value) {
    std::replace(value.begin(), value.end(), L'\r', L' ');
    std::replace(value.begin(), value.end(), L'\n', L' ');
    return value;
}

struct ImportedEntry {
    std::wstring path;
    std::wstring title;
    std::wstring artist;
    double durationSeconds = 0.0;
};

} // namespace

std::wstring AudioTrack::DisplayName() const {
    const std::size_t separator = filePath.find_last_of(L"\\/");
    const std::size_t start = separator == std::wstring::npos ? 0 : separator + 1;
    const std::size_t dot = filePath.find_last_of(L'.');
    const std::size_t end = dot == std::wstring::npos || dot < start ? filePath.size() : dot;
    return filePath.substr(start, end - start);
}

std::wstring AudioTrack::Extension() const {
    const std::size_t dot = ExtensionPosition(filePath);
    if (dot == std::wstring::npos) {
        return {};
    }
    std::wstring extension = filePath.substr(dot + 1);
    std::transform(extension.begin(), extension.end(), extension.begin(), [](wchar_t character) {
        return static_cast<wchar_t>(std::towupper(character));
    });
    return extension;
}

const std::vector<AudioTrack>& Playlist::Tracks() const noexcept {
    return tracks_;
}

const AudioTrack* Playlist::CurrentTrack() const noexcept {
    return FindById(currentId_);
}

const AudioTrack* Playlist::FindById(std::uint64_t id) const noexcept {
    const auto iterator = std::find_if(tracks_.begin(), tracks_.end(), [id](const AudioTrack& track) {
        return track.id == id;
    });
    return iterator == tracks_.end() ? nullptr : &*iterator;
}

const AudioTrack* Playlist::FindByPath(const std::wstring& path) const {
    if (path.empty()) {
        return nullptr;
    }
    std::wstring fullPath;
    const std::wstring& soughtPath = GetFullPath(path, fullPath) ? fullPath : path;
    const auto iterator = std::find_if(tracks_.begin(), tracks_.end(), [&soughtPath](const AudioTrack& track) {
        return CompareNoCase(track.filePath, soughtPath) == 0;
    });
    return iterator == tracks_.end() ? nullptr : &*iterator;
}

int Playlist::CurrentIndex() const noexcept {
    for (std::size_t index = 0; index < tracks_.size(); ++index) {
        if (tracks_[index].id == currentId_) {
            return static_cast<int>(index);
        }
    }
    return -1;
}

std::uint64_t Playlist::CurrentId() const noexcept {
    return currentId_;
}

bool Playlist::IsSupported(const std::wstring& path) {
    const std::size_t dot = ExtensionPosition(path);
    if (dot == std::wstring::npos) {
        return false;
    }
    const std::wstring extension = path.substr(dot);
    const bool knownExtension = std::any_of(std::begin(SupportedExtensions), std::end(SupportedExtensions),
        [&extension](const wchar_t* supported) {
            return CompareStringOrdinal(extension.c_str(), -1, supported, -1, TRUE) == CSTR_EQUAL;
        });
    if (knownExtension) {
        return true;
    }
    PERCEIVED perceived = PERCEIVED_TYPE_UNSPECIFIED;
    PERCEIVEDFLAG flags = PERCEIVEDFLAG_UNDEFINED;
    return SUCCEEDED(AssocGetPerceivedType(extension.c_str(), &perceived, &flags, nullptr)) &&
        perceived == PERCEIVED_TYPE_AUDIO;
}

int Playlist::AddFiles(const std::vector<std::wstring>& paths) {
    int added = 0;
    for (const std::wstring& path : paths) {
        if (IsBlank(path) || !IsSupported(path)) {
            continue;
        }
        std::wstring fullPath;
        if (!GetFullPath(path, fullPath)) {
            continue;
        }
        const auto existing = std::find_if(tracks_.begin(), tracks_.end(), [&fullPath](const AudioTrack& track) {
            return CompareNoCase(track.filePath, fullPath) == 0;
        });
        if (existing != tracks_.end()) {
            continue;
        }
        AudioTrack track;
        track.id = nextId_++;
        track.filePath = std::move(fullPath);
        tracks_.push_back(std::move(track));
        ++added;
    }
    return added;
}

bool Playlist::SetCurrentById(std::uint64_t id) {
    const AudioTrack* track = FindById(id);
    currentId_ = track == nullptr ? 0 : track->id;
    return track != nullptr;
}

bool Playlist::SetTrackMetadata(std::uint64_t id, std::wstring title, std::wstring artist,
    std::wstring album, double durationSeconds) {
    const auto iterator = std::find_if(tracks_.begin(), tracks_.end(), [id](const AudioTrack& track) {
        return track.id == id;
    });
    if (iterator == tracks_.end()) {
        return false;
    }
    iterator->title = std::move(title);
    iterator->artist = std::move(artist);
    iterator->album = std::move(album);
    iterator->durationSeconds = std::max(0.0, durationSeconds);
    iterator->metadataLoaded = true;
    return true;
}

const AudioTrack* Playlist::SelectFirst() noexcept {
    currentId_ = tracks_.empty() ? 0 : tracks_.front().id;
    return CurrentTrack();
}

bool Playlist::RemoveIds(const std::vector<std::uint64_t>& ids) {
    const bool removedCurrent = currentId_ != 0 &&
        std::find(ids.begin(), ids.end(), currentId_) != ids.end();
    tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(), [&ids](const AudioTrack& track) {
        return std::find(ids.begin(), ids.end(), track.id) != ids.end();
    }), tracks_.end());
    if (removedCurrent) {
        currentId_ = 0;
    }
    return removedCurrent;
}

void Playlist::Clear() noexcept {
    tracks_.clear();
    currentId_ = 0;
}

void Playlist::SortByName() {
    std::stable_sort(tracks_.begin(), tracks_.end(), [](const AudioTrack& left, const AudioTrack& right) {
        return CompareNoCase(left.DisplayName(), right.DisplayName()) < 0;
    });
}

void Playlist::SortByPath() {
    std::stable_sort(tracks_.begin(), tracks_.end(), [](const AudioTrack& left, const AudioTrack& right) {
        return CompareNoCase(left.filePath, right.filePath) < 0;
    });
}

void Playlist::SortByColumn(PlaylistColumn column, bool ascending) {
    switch (column) {
    case PlaylistColumn::Number:
        if (!ascending) {
            std::reverse(tracks_.begin(), tracks_.end());
        }
        break;
    case PlaylistColumn::Title:
        std::stable_sort(tracks_.begin(), tracks_.end(), [ascending](const AudioTrack& left, const AudioTrack& right) {
            const int result = CompareNoCase(DisplayTitle(left), DisplayTitle(right));
            return ascending ? result < 0 : result > 0;
        });
        break;
    case PlaylistColumn::Artist:
        std::stable_sort(tracks_.begin(), tracks_.end(), [ascending](const AudioTrack& left, const AudioTrack& right) {
            const int result = CompareNoCase(ArtistName(left), ArtistName(right));
            return ascending ? result < 0 : result > 0;
        });
        break;
    case PlaylistColumn::Album:
        std::stable_sort(tracks_.begin(), tracks_.end(), [ascending](const AudioTrack& left, const AudioTrack& right) {
            const int result = CompareNoCase(AlbumName(left), AlbumName(right));
            return ascending ? result < 0 : result > 0;
        });
        break;
    case PlaylistColumn::Duration:
        std::stable_sort(tracks_.begin(), tracks_.end(), [ascending](const AudioTrack& left, const AudioTrack& right) {
            const double unknown = std::numeric_limits<double>::max();
            const double a = left.durationSeconds > 0.0 ? left.durationSeconds : unknown;
            const double b = right.durationSeconds > 0.0 ? right.durationSeconds : unknown;
            return ascending ? a < b : a > b;
        });
        break;
    }
}

bool Playlist::Reorder(const std::vector<std::uint64_t>& ids, std::uint64_t beforeId) {
    if (ids.empty()) {
        return false;
    }
    std::vector<AudioTrack> moved;
    std::vector<AudioTrack> remaining;
    moved.reserve(ids.size());
    remaining.reserve(tracks_.size());
    for (AudioTrack& track : tracks_) {
        if (std::find(ids.begin(), ids.end(), track.id) != ids.end()) {
            moved.push_back(track);
        } else {
            remaining.push_back(track);
        }
    }
    if (moved.empty()) {
        return false;
    }
    std::size_t insertAt = remaining.size();
    if (beforeId != 0) {
        const auto target = std::find_if(remaining.begin(), remaining.end(), [beforeId](const AudioTrack& track) {
            return track.id == beforeId;
        });
        if (target == remaining.end()) {
            return false;
        }
        insertAt = static_cast<std::size_t>(target - remaining.begin());
    }
    remaining.insert(remaining.begin() + static_cast<std::ptrdiff_t>(insertAt),
        std::make_move_iterator(moved.begin()), std::make_move_iterator(moved.end()));
    tracks_ = std::move(remaining);
    return true;
}

int Playlist::ImportPlaylist(const std::wstring& filePath) {
    std::string bytes;
    if (!ReadAllBytes(filePath, bytes)) {
        return -1;
    }
    const std::wstring extension = FileExtension(filePath);
    const bool utf8 = CompareNoCase(extension, L".M3U8") == 0;
    const std::wstring text = DecodeText(bytes, utf8);
    const bool pls = CompareNoCase(extension, L".PLS") == 0;
    std::vector<ImportedEntry> entries;

    if (pls) {
        std::map<int, std::wstring> files;
        std::map<int, std::wstring> titles;
        std::map<int, double> lengths;
        for (const std::wstring& raw : SplitLines(text)) {
            const std::wstring line = Trim(raw);
            const std::size_t equals = line.find(L'=');
            if (equals == std::wstring::npos) {
                continue;
            }
            const std::wstring key = Trim(line.substr(0, equals));
            const std::wstring value = Trim(line.substr(equals + 1));
            if (key.size() < 5 || !AllDigits(key.substr(4))) {
                continue;
            }
            const int index = std::stoi(key.substr(4));
            if (StartsWith(key, L"File")) {
                files[index] = value;
            } else if (StartsWith(key, L"Title")) {
                titles[index] = value;
            } else if (StartsWith(key, L"Length")) {
                lengths[index] = std::max(0.0, _wtof(value.c_str()));
            }
        }
        for (const auto& item : files) {
            ImportedEntry entry;
            entry.path = ResolveRelativePath(filePath, item.second);
            auto title = titles.find(item.first);
            entry.title = title == titles.end() ? std::wstring{} : title->second;
            auto length = lengths.find(item.first);
            entry.durationSeconds = length == lengths.end() ? 0.0 : length->second;
            entries.push_back(std::move(entry));
        }
    } else {
        std::wstring pendingTitle;
        std::wstring pendingArtist;
        double pendingDuration = 0.0;
        for (const std::wstring& raw : SplitLines(text)) {
            const std::wstring line = Trim(raw);
            if (line.empty()) {
                continue;
            }
            if (StartsWith(line, L"#EXTINF:")) {
                const std::wstring info = line.substr(8);
                const std::size_t comma = info.find(L',');
                if (comma != std::wstring::npos) {
                    pendingDuration = std::max(0.0, _wtof(Trim(info.substr(0, comma)).c_str()));
                    const std::wstring meta = Trim(info.substr(comma + 1));
                    const std::size_t dash = meta.find(L" - ");
                    if (dash != std::wstring::npos) {
                        pendingArtist = Trim(meta.substr(0, dash));
                        pendingTitle = Trim(meta.substr(dash + 3));
                    } else {
                        pendingArtist.clear();
                        pendingTitle = meta;
                    }
                } else {
                    pendingDuration = std::max(0.0, _wtof(Trim(info).c_str()));
                }
                continue;
            }
            if (line[0] == L'#') {
                continue;
            }
            ImportedEntry entry;
            entry.path = ResolveRelativePath(filePath, line);
            entry.title = pendingTitle;
            entry.artist = pendingArtist;
            entry.durationSeconds = pendingDuration;
            entries.push_back(std::move(entry));
            pendingTitle.clear();
            pendingArtist.clear();
            pendingDuration = 0.0;
        }
    }

    std::vector<std::wstring> paths;
    paths.reserve(entries.size());
    for (const ImportedEntry& entry : entries) {
        if (!entry.path.empty()) {
            paths.push_back(entry.path);
        }
    }
    const int added = AddFiles(paths);
    for (const ImportedEntry& entry : entries) {
        const AudioTrack* track = FindByPath(entry.path);
        if (track != nullptr && !track->metadataLoaded &&
            (!entry.title.empty() || !entry.artist.empty() || entry.durationSeconds > 0.0)) {
            SetTrackMetadata(track->id, entry.title, entry.artist, L"", entry.durationSeconds);
        }
    }
    return added;
}

int Playlist::ExportPlaylist(const std::wstring& filePath) const {
    if (filePath.empty()) {
        return -1;
    }
    const std::wstring extension = FileExtension(filePath);
    const bool pls = CompareNoCase(extension, L".PLS") == 0;
    std::string output = "\xEF\xBB\xBF";
    const auto appendLine = [&output](const std::string& line) {
        output += line;
        output += "\r\n";
    };
    if (!pls) {
        appendLine("#EXTM3U");
        for (const AudioTrack& track : tracks_) {
            std::wstring title = SanitizeMeta(DisplayTitle(track));
            if (!track.artist.empty()) {
                title = SanitizeMeta(track.artist) + L" - " + title;
            }
            const int seconds = track.durationSeconds > 0.0
                ? static_cast<int>(track.durationSeconds + 0.5) : -1;
            appendLine("#EXTINF:" + std::to_string(seconds) + "," + EncodeUtf8(title));
            appendLine(EncodeUtf8(track.filePath));
        }
    } else {
        appendLine("[playlist]");
        appendLine("Version=2");
        appendLine("NumberOfEntries=" + std::to_string(tracks_.size()));
        for (std::size_t index = 0; index < tracks_.size(); ++index) {
            const AudioTrack& track = tracks_[index];
            const std::string number = std::to_string(index + 1);
            appendLine("File" + number + "=" + EncodeUtf8(track.filePath));
            appendLine("Title" + number + "=" + EncodeUtf8(SanitizeMeta(DisplayTitle(track))));
            appendLine("Length" + number + "=" + std::to_string(
                track.durationSeconds > 0.0 ? static_cast<int>(track.durationSeconds + 0.5) : -1));
        }
    }
    return WriteAllBytes(filePath, output) ? static_cast<int>(tracks_.size()) : -1;
}

const AudioTrack* Playlist::Next(PlaybackMode mode, bool natural) const {
    if (tracks_.empty()) {
        return nullptr;
    }
    const int currentIndex = CurrentIndex();
    if (currentIndex < 0) {
        return &tracks_.front();
    }
    if (natural && mode == PlaybackMode::RepeatOne) {
        return CurrentTrack();
    }
    if (mode == PlaybackMode::Shuffle) {
        if (tracks_.size() == 1) {
            return &tracks_.front();
        }
        std::uniform_int_distribution<std::size_t> distribution(0, tracks_.size() - 2);
        std::size_t index = distribution(RandomEngine());
        if (index >= static_cast<std::size_t>(currentIndex)) {
            ++index;
        }
        return &tracks_[index];
    }
    if (natural && mode == PlaybackMode::Sequential &&
        static_cast<std::size_t>(currentIndex) >= tracks_.size() - 1) {
        return nullptr;
    }
    return &tracks_[(static_cast<std::size_t>(currentIndex) + 1) % tracks_.size()];
}

const AudioTrack* Playlist::Previous() const noexcept {
    if (tracks_.empty()) {
        return nullptr;
    }
    const int currentIndex = CurrentIndex();
    if (currentIndex < 0) {
        return &tracks_.front();
    }
    const std::size_t index = currentIndex == 0 ? tracks_.size() - 1 :
        static_cast<std::size_t>(currentIndex - 1);
    return &tracks_[index];
}

} // namespace lockking
