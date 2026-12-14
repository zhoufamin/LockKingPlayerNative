#include "OnlineLyrics.h"

#include <shlobj.h>
#include <winhttp.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <cwctype>
#include <deque>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>

namespace lockking {
namespace {

constexpr std::size_t MaxResponseBytes = 4 * 1024 * 1024;

struct HttpHandle {
    HINTERNET value = nullptr;
    ~HttpHandle() {
        if (value != nullptr) {
            WinHttpCloseHandle(value);
        }
    }
};

struct FileHandle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~FileHandle() {
        if (value != INVALID_HANDLE_VALUE) {
            CloseHandle(value);
        }
    }
};

std::wstring NormalizeText(const std::wstring& value) {
    std::wstring result;
    result.reserve(value.size());
    bool pendingSpace = false;
    for (wchar_t character : value) {
        if (std::iswspace(character) != 0) {
            pendingSpace = !result.empty();
            continue;
        }
        if (pendingSpace) {
            result.push_back(L' ');
            pendingSpace = false;
        }
        result.push_back(static_cast<wchar_t>(std::towlower(character)));
    }
    return result;
}

std::wstring PathKey(const std::wstring& path) {
    std::wstring key = path;
    std::transform(key.begin(), key.end(), key.begin(), [](wchar_t character) {
        return static_cast<wchar_t>(std::towlower(character));
    });
    return key;
}

std::wstring FileBaseName(const std::wstring& path) {
    const std::size_t separator = path.find_last_of(L"\\/");
    const std::wstring name = separator == std::wstring::npos ? path : path.substr(separator + 1);
    const std::size_t dot = name.find_last_of(L'.');
    return dot == std::wstring::npos || dot == 0 ? name : name.substr(0, dot);
}

bool DecodeUtf8(const std::string& bytes, std::wstring& text) {
    const char* data = bytes.data();
    std::size_t size = bytes.size();
    if (size >= 3 && static_cast<unsigned char>(data[0]) == 0xef &&
        static_cast<unsigned char>(data[1]) == 0xbb &&
        static_cast<unsigned char>(data[2]) == 0xbf) {
        data += 3;
        size -= 3;
    }
    if (size == 0) {
        text.clear();
        return true;
    }
    if (size > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
        return false;
    }
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data,
        static_cast<int>(size), nullptr, 0);
    if (count <= 0) {
        return false;
    }
    text.resize(static_cast<std::size_t>(count));
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data,
        static_cast<int>(size), text.data(), count) == count;
}

std::string EncodeUtf8(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    if (text.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
        return {};
    }
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (count <= 0) {
        return {};
    }
    std::string bytes(static_cast<std::size_t>(count), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), bytes.data(), count, nullptr, nullptr) != count) {
        return {};
    }
    return bytes;
}

std::wstring UrlEncode(const std::wstring& text) {
    const std::string bytes = EncodeUtf8(text);
    constexpr wchar_t Hex[] = L"0123456789ABCDEF";
    std::wstring encoded;
    encoded.reserve(bytes.size() * 3);
    for (unsigned char byte : bytes) {
        if ((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
            (byte >= '0' && byte <= '9') || byte == '-' || byte == '_' || byte == '.' || byte == '~') {
            encoded.push_back(static_cast<wchar_t>(byte));
        } else {
            encoded.push_back(L'%');
            encoded.push_back(Hex[byte >> 4]);
            encoded.push_back(Hex[byte & 0x0f]);
        }
    }
    return encoded;
}

bool HttpGet(const std::wstring& target, std::string& body) {
    HttpHandle session{ WinHttpOpen(L"Mozilla/5.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0) };
    if (session.value == nullptr || !WinHttpSetTimeouts(session.value, 4000, 4000, 4000, 4000)) {
        return false;
    }
    DWORD secureProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    WinHttpSetOption(session.value, WINHTTP_OPTION_SECURE_PROTOCOLS,
        &secureProtocols, sizeof(secureProtocols));

    HttpHandle connection{ WinHttpConnect(session.value, L"music.163.com",
        INTERNET_DEFAULT_HTTPS_PORT, 0) };
    if (connection.value == nullptr) {
        return false;
    }
    HttpHandle request{ WinHttpOpenRequest(connection.value, L"GET", target.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) };
    if (request.value == nullptr) {
        return false;
    }
    WinHttpAddRequestHeaders(request.value, L"Cache-Control: no-cache\r\nPragma: no-cache",
        static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);
    if (!WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.value, nullptr)) {
        return false;
    }
    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX) ||
        status != 200) {
        return false;
    }

    body.clear();
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.value, &available)) {
            return false;
        }
        if (available == 0) {
            break;
        }
        if (available > MaxResponseBytes || body.size() + available > MaxResponseBytes) {
            return false;
        }
        std::string chunk(available, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(request.value, chunk.data(), available, &read)) {
            return false;
        }
        if (read == 0) {
            break;
        }
        body.append(chunk.data(), read);
    }
    return true;
}

struct JsonValue {
    enum class Type { Null, Bool, Number, String, Object, Array };

    Type type = Type::Null;
    bool boolValue = false;
    double numberValue = 0.0;
    std::wstring stringValue;
    std::vector<std::pair<std::wstring, JsonValue>> objectValue;
    std::vector<JsonValue> arrayValue;

    const JsonValue* Find(const wchar_t* name) const {
        if (type != Type::Object) {
            return nullptr;
        }
        for (const auto& member : objectValue) {
            if (member.first == name) {
                return &member.second;
            }
        }
        return nullptr;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::wstring& text) : text_(text) {
    }

    bool Parse(JsonValue& value) {
        SkipSpace();
        if (!ParseValue(value, 0)) {
            return false;
        }
        SkipSpace();
        return position_ == text_.size();
    }

private:
    void SkipSpace() {
        while (position_ < text_.size() && std::iswspace(text_[position_]) != 0) {
            ++position_;
        }
    }

    bool ParseValue(JsonValue& value, int depth) {
        if (depth > 64 || position_ >= text_.size()) {
            return false;
        }
        switch (text_[position_]) {
        case L'n': return ParseLiteral(L"null", JsonValue::Type::Null, value);
        case L't':
            value.boolValue = true;
            return ParseLiteral(L"true", JsonValue::Type::Bool, value);
        case L'f':
            value.boolValue = false;
            return ParseLiteral(L"false", JsonValue::Type::Bool, value);
        case L'"':
            value.type = JsonValue::Type::String;
            return ParseString(value.stringValue);
        case L'{': return ParseObject(value, depth + 1);
        case L'[': return ParseArray(value, depth + 1);
        default: return ParseNumber(value);
        }
    }

    bool ParseLiteral(const wchar_t* literal, JsonValue::Type type, JsonValue& value) {
        const std::size_t length = std::char_traits<wchar_t>::length(literal);
        if (text_.compare(position_, length, literal) != 0) {
            return false;
        }
        position_ += length;
        value.type = type;
        return true;
    }

    bool ParseHex(std::uint32_t& value) {
        if (text_.size() - position_ < 4) {
            return false;
        }
        value = 0;
        for (int index = 0; index < 4; ++index) {
            const wchar_t character = text_[position_++];
            value <<= 4;
            if (character >= L'0' && character <= L'9') {
                value |= static_cast<std::uint32_t>(character - L'0');
            } else if (character >= L'a' && character <= L'f') {
                value |= static_cast<std::uint32_t>(character - L'a' + 10);
            } else if (character >= L'A' && character <= L'F') {
                value |= static_cast<std::uint32_t>(character - L'A' + 10);
            } else {
                return false;
            }
        }
        return true;
    }

    bool ParseString(std::wstring& value) {
        if (position_ >= text_.size() || text_[position_++] != L'"') {
            return false;
        }
        value.clear();
        while (position_ < text_.size()) {
            wchar_t character = text_[position_++];
            if (character == L'"') {
                return true;
            }
            if (character < 0x20) {
                return false;
            }
            if (character != L'\\') {
                value.push_back(character);
                continue;
            }
            if (position_ >= text_.size()) {
                return false;
            }
            character = text_[position_++];
            switch (character) {
            case L'"': value.push_back(L'"'); break;
            case L'\\': value.push_back(L'\\'); break;
            case L'/': value.push_back(L'/'); break;
            case L'b': value.push_back(L'\b'); break;
            case L'f': value.push_back(L'\f'); break;
            case L'n': value.push_back(L'\n'); break;
            case L'r': value.push_back(L'\r'); break;
            case L't': value.push_back(L'\t'); break;
            case L'u': {
                std::uint32_t codePoint = 0;
                if (!ParseHex(codePoint)) {
                    return false;
                }
                if (codePoint >= 0xd800 && codePoint <= 0xdbff) {
                    if (text_.size() - position_ < 6 || text_[position_] != L'\\' ||
                        text_[position_ + 1] != L'u') {
                        return false;
                    }
                    position_ += 2;
                    std::uint32_t low = 0;
                    if (!ParseHex(low) || low < 0xdc00 || low > 0xdfff) {
                        return false;
                    }
                    codePoint = 0x10000 + ((codePoint - 0xd800) << 10) + (low - 0xdc00);
                } else if (codePoint >= 0xdc00 && codePoint <= 0xdfff) {
                    return false;
                }
                if (codePoint <= 0xffff) {
                    value.push_back(static_cast<wchar_t>(codePoint));
                } else {
                    codePoint -= 0x10000;
                    value.push_back(static_cast<wchar_t>(0xd800 + (codePoint >> 10)));
                    value.push_back(static_cast<wchar_t>(0xdc00 + (codePoint & 0x3ff)));
                }
                break;
            }
            default: return false;
            }
        }
        return false;
    }

    bool ParseNumber(JsonValue& value) {
        const std::size_t begin = position_;
        if (position_ < text_.size() && text_[position_] == L'-') {
            ++position_;
        }
        if (position_ >= text_.size()) {
            return false;
        }
        if (text_[position_] == L'0') {
            ++position_;
        } else if (text_[position_] >= L'1' && text_[position_] <= L'9') {
            while (position_ < text_.size() && text_[position_] >= L'0' && text_[position_] <= L'9') {
                ++position_;
            }
        } else {
            return false;
        }
        if (position_ < text_.size() && text_[position_] == L'.') {
            ++position_;
            const std::size_t digits = position_;
            while (position_ < text_.size() && text_[position_] >= L'0' && text_[position_] <= L'9') {
                ++position_;
            }
            if (position_ == digits) {
                return false;
            }
        }
        if (position_ < text_.size() && (text_[position_] == L'e' || text_[position_] == L'E')) {
            ++position_;
            if (position_ < text_.size() && (text_[position_] == L'+' || text_[position_] == L'-')) {
                ++position_;
            }
            const std::size_t digits = position_;
            while (position_ < text_.size() && text_[position_] >= L'0' && text_[position_] <= L'9') {
                ++position_;
            }
            if (position_ == digits) {
                return false;
            }
        }
        const std::wstring token = text_.substr(begin, position_ - begin);
        wchar_t* end = nullptr;
        const double number = std::wcstod(token.c_str(), &end);
        if (end != token.c_str() + token.size() || !std::isfinite(number)) {
            return false;
        }
        value.type = JsonValue::Type::Number;
        value.numberValue = number;
        return true;
    }

    bool ParseObject(JsonValue& value, int depth) {
        if (depth > 64) {
            return false;
        }
        ++position_;
        value.type = JsonValue::Type::Object;
        value.objectValue.clear();
        SkipSpace();
        if (position_ < text_.size() && text_[position_] == L'}') {
            ++position_;
            return true;
        }
        for (;;) {
            SkipSpace();
            std::wstring name;
            if (!ParseString(name)) {
                return false;
            }
            SkipSpace();
            if (position_ >= text_.size() || text_[position_++] != L':') {
                return false;
            }
            SkipSpace();
            JsonValue member;
            if (!ParseValue(member, depth)) {
                return false;
            }
            value.objectValue.emplace_back(std::move(name), std::move(member));
            SkipSpace();
            if (position_ >= text_.size()) {
                return false;
            }
            const wchar_t separator = text_[position_++];
            if (separator == L'}') {
                return true;
            }
            if (separator != L',') {
                return false;
            }
        }
    }

    bool ParseArray(JsonValue& value, int depth) {
        if (depth > 64) {
            return false;
        }
        ++position_;
        value.type = JsonValue::Type::Array;
        value.arrayValue.clear();
        SkipSpace();
        if (position_ < text_.size() && text_[position_] == L']') {
            ++position_;
            return true;
        }
        for (;;) {
            SkipSpace();
            JsonValue item;
            if (!ParseValue(item, depth)) {
                return false;
            }
            value.arrayValue.push_back(std::move(item));
            SkipSpace();
            if (position_ >= text_.size()) {
                return false;
            }
            const wchar_t separator = text_[position_++];
            if (separator == L']') {
                return true;
            }
            if (separator != L',') {
                return false;
            }
        }
    }

    const std::wstring& text_;
    std::size_t position_ = 0;
};

std::vector<std::wstring> ArtistTokens(const std::wstring& artist) {
    std::vector<std::wstring> tokens;
    std::wstring current;
    const auto flush = [&tokens, &current] {
        const std::wstring normalized = NormalizeText(current);
        if (!normalized.empty()) {
            tokens.push_back(normalized);
        }
        current.clear();
    };
    for (wchar_t character : artist) {
        if (character == L'/' || character == L'\\' || character == L',' || character == L'，' ||
            character == L'、' || character == L';' || character == L'；' || character == L'&' ||
            character == L'＆') {
            flush();
        } else {
            current.push_back(character);
        }
    }
    flush();
    return tokens;
}

bool ArtistsMatch(const std::vector<std::wstring>& local,
    const std::vector<std::wstring>& candidate) {
    if (local.empty() || candidate.empty()) {
        return false;
    }
    for (const std::wstring& localArtist : local) {
        if (std::find(candidate.begin(), candidate.end(), localArtist) == candidate.end()) {
            return false;
        }
    }
    return true;
}

std::vector<OnlineLyricsCandidate> ParseCandidates(const std::string& body) {
    std::wstring json;
    if (!DecodeUtf8(body, json)) {
        return {};
    }
    JsonValue root;
    if (!JsonParser(json).Parse(root)) {
        return {};
    }
    const JsonValue* result = root.Find(L"result");
    const JsonValue* songs = result != nullptr ? result->Find(L"songs") : nullptr;
    if (songs == nullptr || songs->type != JsonValue::Type::Array) {
        return {};
    }

    std::vector<OnlineLyricsCandidate> candidates;
    for (const JsonValue& song : songs->arrayValue) {
        const JsonValue* id = song.Find(L"id");
        const JsonValue* name = song.Find(L"name");
        const JsonValue* duration = song.Find(L"duration");
        const JsonValue* artists = song.Find(L"artists");
        if (id == nullptr || id->type != JsonValue::Type::Number || id->numberValue <= 0.0 ||
            id->numberValue > 9007199254740991.0 || name == nullptr ||
            name->type != JsonValue::Type::String) {
            continue;
        }
        OnlineLyricsCandidate candidate;
        candidate.id = static_cast<std::uint64_t>(id->numberValue);
        candidate.title = name->stringValue;
        if (duration != nullptr && duration->type == JsonValue::Type::Number &&
            std::isfinite(duration->numberValue) && duration->numberValue > 0.0) {
            candidate.durationSeconds = duration->numberValue / 1000.0;
        }
        if (artists != nullptr && artists->type == JsonValue::Type::Array) {
            for (const JsonValue& artist : artists->arrayValue) {
                const JsonValue* artistName = artist.Find(L"name");
                if (artistName != nullptr && artistName->type == JsonValue::Type::String) {
                    if (!candidate.artist.empty()) {
                        candidate.artist += L"/";
                    }
                    candidate.artist += artistName->stringValue;
                }
            }
        }
        if (const JsonValue* album = song.Find(L"album"); album != nullptr) {
            if (const JsonValue* albumName = album->Find(L"name");
                albumName != nullptr && albumName->type == JsonValue::Type::String) {
                candidate.album = albumName->stringValue;
            }
        }
        candidates.push_back(std::move(candidate));
    }
    return candidates;
}

// 返回按匹配度从高到低排序的候选歌曲 ID，调用方依次尝试下载。
std::vector<std::uint64_t> SelectCandidates(const std::vector<OnlineLyricsCandidate>& candidates,
    const std::wstring& title, const std::wstring& artist, double durationSeconds,
    std::size_t limit) {
    const std::wstring normalizedTitle = NormalizeText(title);
    if (normalizedTitle.empty() || limit == 0) {
        return {};
    }
    const std::vector<std::wstring> localArtists = ArtistTokens(artist);
    const bool hasArtist = !localArtists.empty();
    std::vector<std::pair<int, std::uint64_t>> scored;
    for (const OnlineLyricsCandidate& candidate : candidates) {
        const std::wstring candidateTitle = NormalizeText(candidate.title);
        if (candidateTitle.empty()) {
            continue;
        }
        const bool exact = candidateTitle == normalizedTitle;
        const bool contains = !exact &&
            (candidateTitle.find(normalizedTitle) != std::wstring::npos ||
                normalizedTitle.find(candidateTitle) != std::wstring::npos);
        if (!exact && !contains) {
            continue;
        }
        const bool hasDuration = durationSeconds > 0.0 && candidate.durationSeconds > 0.0;
        const double difference = hasDuration
            ? std::abs(candidate.durationSeconds - durationSeconds) : 0.0;
        if (hasArtist) {
            if (!ArtistsMatch(localArtists, ArtistTokens(candidate.artist))) {
                continue;
            }
        } else if (!hasDuration || difference > 5.0) {
            continue;
        }
        // 非精确标题只在时长接近时接受，避免匹配到伴奏或片段版本。
        if (contains && (!hasDuration || difference > 10.0)) {
            continue;
        }
        int score = exact ? 100 : 70;
        if (hasDuration) {
            if (difference <= 2.0) {
                score += 30;
            } else if (difference <= 5.0) {
                score += 20;
            } else if (difference <= 10.0) {
                score += 10;
            }
        }
        scored.emplace_back(score, candidate.id);
    }
    std::stable_sort(scored.begin(), scored.end(),
        [](const std::pair<int, std::uint64_t>& left,
            const std::pair<int, std::uint64_t>& right) {
            return left.first > right.first;
        });
    std::vector<std::uint64_t> ids;
    ids.reserve((std::min)(limit, scored.size()));
    for (const std::pair<int, std::uint64_t>& entry : scored) {
        if (ids.size() >= limit) {
            break;
        }
        ids.push_back(entry.second);
    }
    return ids;
}

bool ParseLyric(const std::string& body, std::wstring& lyric) {
    std::wstring json;
    if (!DecodeUtf8(body, json)) {
        return false;
    }
    JsonValue root;
    if (!JsonParser(json).Parse(root)) {
        return false;
    }
    const JsonValue* lrc = root.Find(L"lrc");
    const JsonValue* value = lrc != nullptr ? lrc->Find(L"lyric") : nullptr;
    if (value == nullptr || value->type != JsonValue::Type::String) {
        return false;
    }
    lyric = value->stringValue;
    return true;
}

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

std::wstring CachePathForTrack(const std::wstring& filePath) {
    std::wstring directory = LocalAppDataPath();
    if (directory.empty()) {
        return {};
    }
    directory += L"\\LockKingPlayerNative";
    if (!CreateDirectoryW(directory.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
        return {};
    }
    directory += L"\\OnlineLyrics";
    if (!CreateDirectoryW(directory.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
        return {};
    }

    std::uint64_t hash = 14695981039346656037ULL;
    for (wchar_t character : filePath) {
        hash ^= static_cast<std::uint16_t>(std::towlower(character));
        hash *= 1099511628211ULL;
    }
    constexpr wchar_t Hex[] = L"0123456789abcdef";
    std::wstring name;
    name.reserve(20);
    for (int shift = 60; shift >= 0; shift -= 4) {
        name.push_back(Hex[(hash >> shift) & 0x0f]);
    }
    return directory + L"\\" + name + L".lrc";
}

void WriteBytes(const std::wstring& path, const std::string& bytes) {
    if (path.empty() || bytes.empty()) {
        return;
    }
    FileHandle file{ CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr) };
    if (file.value == INVALID_HANDLE_VALUE) {
        return;
    }
    std::size_t written = 0;
    while (written < bytes.size()) {
        DWORD count = 0;
        const DWORD remaining = static_cast<DWORD>((std::min)(bytes.size() - written,
            static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
        if (!WriteFile(file.value, bytes.data() + written, remaining, &count, nullptr) || count == 0) {
            return;
        }
        written += count;
    }
}

void SaveCache(const std::wstring& path, const std::wstring& lyric) {
    WriteBytes(path, EncodeUtf8(lyric));
}

// 把歌词写成歌曲同目录的同名 LRC（UTF-8 带 BOM），之后播放会直接走本地歌词。
void SaveLocalLyrics(const std::wstring& audioPath, const std::wstring& lyric) {
    const std::wstring path = LrcReader::LrcPathForTrack(audioPath);
    const std::string text = EncodeUtf8(lyric);
    if (path.empty() || text.empty()) {
        return;
    }
    std::string bytes;
    bytes.reserve(text.size() + 3);
    bytes.append("\xEF\xBB\xBF");
    bytes.append(text);
    WriteBytes(path, bytes);
}

} // namespace

struct OnlineLyricsWorker::Impl {
    Impl(HWND window, UINT readyMessage, UINT searchMessage)
        : window(window), readyMessage(readyMessage), searchMessage(searchMessage),
          worker(&Impl::Run, this) {
    }

    ~Impl() {
        Stop();
    }

    bool IsStopping() {
        std::lock_guard<std::mutex> lock(mutex);
        return stopping;
    }

    void Request(Task task) {
        if (task.filePath.empty()) {
            return;
        }
        const std::wstring key = PathKey(task.filePath);
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (stopping || key == activePath) {
                return;
            }
            for (const Task& pending : requests) {
                if (PathKey(pending.filePath) == key) {
                    return;
                }
            }
            // 只保留最新曲目，避免快速切歌后继续下载已不再需要的歌词。
            requests.clear();
            requests.push_back(std::move(task));
        }
        condition.notify_one();
    }

    void RequestById(std::uint64_t trackId, const std::wstring& filePath, std::uint64_t songId) {
        if (filePath.empty() || songId == 0) {
            return;
        }
        Task task;
        task.kind = Task::Kind::ById;
        task.trackId = trackId;
        task.filePath = filePath;
        task.songId = songId;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (stopping) {
                return;
            }
            requests.clear();
            requests.push_back(std::move(task));
        }
        condition.notify_one();
    }

    void Search(std::wstring query) {
        if (NormalizeText(query).empty()) {
            return;
        }
        Task task;
        task.kind = Task::Kind::Search;
        task.query = std::move(query);
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (stopping) {
                return;
            }
            searches.clear();
            searches.push_back(std::move(task));
        }
        condition.notify_one();
    }

    std::vector<Result> DrainResults() {
        std::vector<Result> drained;
        std::lock_guard<std::mutex> lock(mutex);
        drained.swap(results);
        return drained;
    }

    std::vector<OnlineLyricsSearchResult> DrainSearchResults() {
        std::vector<OnlineLyricsSearchResult> drained;
        std::lock_guard<std::mutex> lock(mutex);
        drained.swap(searchResults);
        return drained;
    }

    bool Process(const Task& task, std::vector<LrcLine>& lines) {
        const std::wstring cachePath = CachePathForTrack(task.filePath);
        if (!cachePath.empty()) {
            lines = LrcReader::LoadFile(cachePath);
            if (!lines.empty()) {
                return true;
            }
        }

        std::wstring title = task.title;
        std::wstring artist = task.artist;
        const std::wstring baseName = FileBaseName(task.filePath);
        if (title.empty()) {
            title = baseName;
        }
        if (ArtistTokens(artist).empty()) {
            const std::size_t separator = baseName.find(L" - ");
            if (separator != std::wstring::npos && separator > 0 && separator + 3 < baseName.size()) {
                if (NormalizeText(title) == NormalizeText(baseName)) {
                    title = baseName.substr(separator + 3);
                }
                artist = baseName.substr(0, separator);
            }
        }
        if (NormalizeText(title).empty()) {
            return false;
        }

        const std::wstring query = ArtistTokens(artist).empty() ? title : title + L" " + artist;
        std::string body;
        if (!HttpGet(L"/api/search/get/web?s=" + UrlEncode(query) +
                L"&type=1&offset=0&limit=100", body) || IsStopping()) {
            return false;
        }
        const std::vector<std::uint64_t> ids = SelectCandidates(ParseCandidates(body), title,
            artist, task.durationSeconds, 3);
        for (std::uint64_t id : ids) {
            if (IsStopping()) {
                return false;
            }
            if (DownloadLyric(id, task.filePath, lines)) {
                return true;
            }
        }
        return false;
    }

    // 下载指定歌曲的歌词并写入该音频路径的缓存；失败时不写缓存。
    bool DownloadLyric(std::uint64_t songId, const std::wstring& filePath,
        std::vector<LrcLine>& lines) {
        std::string body;
        if (!HttpGet(L"/api/song/lyric?id=" + std::to_wstring(songId) + L"&lv=1&kv=1&tv=-1", body) ||
            IsStopping()) {
            return false;
        }
        std::wstring lyric;
        if (!ParseLyric(body, lyric)) {
            return false;
        }
        lines = LrcReader::Parse(lyric);
        if (lines.empty()) {
            return false;
        }
        const std::wstring cachePath = CachePathForTrack(filePath);
        if (!cachePath.empty()) {
            SaveCache(cachePath, lyric);
        }
        // 同步保存到歌曲目录，方便用户查看和后续直接使用本地歌词。
        SaveLocalLyrics(filePath, lyric);
        return true;
    }

    bool ProcessById(const Task& task, std::vector<LrcLine>& lines) {
        return DownloadLyric(task.songId, task.filePath, lines);
    }

    void Run() {
        for (;;) {
            Task task;
            std::wstring key;
            {
                std::unique_lock<std::mutex> lock(mutex);
                condition.wait(lock, [this] {
                    return stopping || !searches.empty() || !requests.empty();
                });
                if (stopping) {
                    break;
                }
                // 手动搜索属于交互操作，优先于后台自动下载。
                if (!searches.empty()) {
                    task = std::move(searches.front());
                    searches.pop_front();
                } else {
                    task = std::move(requests.front());
                    requests.pop_front();
                    key = PathKey(task.filePath);
                    activePath = key;
                }
            }

            if (task.kind == Task::Kind::Search) {
                OnlineLyricsSearchResult found;
                found.query = task.query;
                const std::wstring query = task.query;
                std::string body;
                if (HttpGet(L"/api/search/get/web?s=" + UrlEncode(query) +
                        L"&type=1&offset=0&limit=100", body)) {
                    found.items = ParseCandidates(body);
                }
                bool notify = false;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (stopping) {
                        break;
                    }
                    searchResults.push_back(std::move(found));
                    notify = true;
                }
                if (notify) {
                    PostMessageW(window, searchMessage, 0, 0);
                }
                continue;
            }

            Result result;
            result.trackId = task.trackId;
            result.filePath = task.filePath;
            result.manual = task.kind == Task::Kind::ById;
            const bool success = result.manual ? ProcessById(task, result.lines)
                                               : Process(task, result.lines);
            bool notify = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                activePath.clear();
                if (stopping) {
                    break;
                }
                // 手动选择失败也要回传，界面才能提示“暂无歌词”。
                if (success || result.manual) {
                    results.push_back(std::move(result));
                    notify = true;
                }
            }
            if (notify) {
                PostMessageW(window, readyMessage, 0, 0);
            }
        }
    }

    void Stop() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
            requests.clear();
            searches.clear();
            results.clear();
            searchResults.clear();
        }
        condition.notify_all();
        if (worker.joinable()) {
            worker.join();
        }
    }

    HWND window = nullptr;
    UINT readyMessage = 0;
    UINT searchMessage = 0;
    std::thread worker;
    std::mutex mutex;
    std::condition_variable condition;
    std::deque<Task> requests;
    std::deque<Task> searches;
    std::vector<Result> results;
    std::vector<OnlineLyricsSearchResult> searchResults;
    std::wstring activePath;
    bool stopping = false;
};

OnlineLyricsWorker::OnlineLyricsWorker(HWND window, UINT readyMessage, UINT searchMessage)
    : impl_(std::make_unique<Impl>(window, readyMessage, searchMessage)) {
}

OnlineLyricsWorker::~OnlineLyricsWorker() = default;

void OnlineLyricsWorker::Request(Task task) {
    impl_->Request(std::move(task));
}

void OnlineLyricsWorker::RequestById(std::uint64_t trackId, const std::wstring& filePath,
    std::uint64_t songId) {
    impl_->RequestById(trackId, filePath, songId);
}

void OnlineLyricsWorker::Search(std::wstring query) {
    impl_->Search(std::move(query));
}

std::vector<OnlineLyricsWorker::Result> OnlineLyricsWorker::DrainResults() {
    return impl_->DrainResults();
}

std::vector<OnlineLyricsSearchResult> OnlineLyricsWorker::DrainSearchResults() {
    return impl_->DrainSearchResults();
}

void OnlineLyricsWorker::Stop() {
    impl_->Stop();
}

} // namespace lockking
