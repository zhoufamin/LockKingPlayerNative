#include "Playlist.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <algorithm>
#include <cwctype>
#include <iterator>
#include <random>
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
