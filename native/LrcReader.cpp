#include "LrcReader.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cwctype>
#include <limits>
#include <utility>
#include <vector>

namespace lockking::LrcReader {
namespace {

struct HandleGuard {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~HandleGuard() {
        if (value != INVALID_HANDLE_VALUE) {
            CloseHandle(value);
        }
    }
};

bool ReadFileBytes(const std::wstring& path, std::vector<char>& bytes) {
    HandleGuard file{ CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr) };
    if (file.value == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.value, &size) || size.QuadPart < 0 ||
        static_cast<unsigned long long>(size.QuadPart) > (std::numeric_limits<DWORD>::max)()) {
        return false;
    }
    bytes.resize(static_cast<std::size_t>(size.QuadPart));
    if (bytes.empty()) {
        return true;
    }
    std::size_t total = 0;
    while (total < bytes.size()) {
        DWORD read = 0;
        if (!ReadFile(file.value, bytes.data() + total,
            static_cast<DWORD>(bytes.size() - total), &read, nullptr)) {
            return false;
        }
        if (read == 0) {
            break;
        }
        total += read;
    }
    bytes.resize(total);
    return true;
}

bool IsContinuation(unsigned char value) {
    return (value & 0xc0) == 0x80;
}

bool DecodeUtf8(const char* data, std::size_t size, std::wstring& text) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(data);
    std::size_t index = size >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf ? 3 : 0;
    text.clear();
    text.reserve(size);
    while (index < size) {
        const unsigned char first = bytes[index++];
        std::uint32_t codePoint = 0;
        if (first <= 0x7f) {
            codePoint = first;
        } else if (first >= 0xc2 && first <= 0xdf) {
            if (size - index < 1 || !IsContinuation(bytes[index])) {
                return false;
            }
            codePoint = (static_cast<std::uint32_t>(first & 0x1f) << 6) |
                static_cast<std::uint32_t>(bytes[index++] & 0x3f);
        } else if (first >= 0xe0 && first <= 0xef) {
            if (size - index < 2) {
                return false;
            }
            const unsigned char second = bytes[index];
            const unsigned char third = bytes[index + 1];
            if (!IsContinuation(second) || !IsContinuation(third) ||
                (first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0)) {
                return false;
            }
            index += 2;
            codePoint = (static_cast<std::uint32_t>(first & 0x0f) << 12) |
                (static_cast<std::uint32_t>(second & 0x3f) << 6) |
                static_cast<std::uint32_t>(third & 0x3f);
        } else if (first >= 0xf0 && first <= 0xf4) {
            if (size - index < 3) {
                return false;
            }
            const unsigned char second = bytes[index];
            const unsigned char third = bytes[index + 1];
            const unsigned char fourth = bytes[index + 2];
            if (!IsContinuation(second) || !IsContinuation(third) || !IsContinuation(fourth) ||
                (first == 0xf0 && second < 0x90) || (first == 0xf4 && second > 0x8f)) {
                return false;
            }
            index += 3;
            codePoint = (static_cast<std::uint32_t>(first & 0x07) << 18) |
                (static_cast<std::uint32_t>(second & 0x3f) << 12) |
                (static_cast<std::uint32_t>(third & 0x3f) << 6) |
                static_cast<std::uint32_t>(fourth & 0x3f);
        } else {
            return false;
        }

        if (codePoint <= 0xffff) {
            text.push_back(static_cast<wchar_t>(codePoint));
        } else {
            codePoint -= 0x10000;
            text.push_back(static_cast<wchar_t>(0xd800 + (codePoint >> 10)));
            text.push_back(static_cast<wchar_t>(0xdc00 + (codePoint & 0x3ff)));
        }
    }
    return true;
}

bool DecodeGb18030(const char* data, std::size_t size, std::wstring& text) {
    if (size >= 3 && reinterpret_cast<const unsigned char*>(data)[0] == 0xef &&
        reinterpret_cast<const unsigned char*>(data)[1] == 0xbb &&
        reinterpret_cast<const unsigned char*>(data)[2] == 0xbf) {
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
    constexpr UINT Gb18030CodePage = 54936;
    DWORD flags = MB_ERR_INVALID_CHARS;
    int count = MultiByteToWideChar(Gb18030CodePage, flags, data, static_cast<int>(size), nullptr, 0);
    if (count == 0 && GetLastError() == ERROR_INVALID_FLAGS) {
        flags = 0;
        count = MultiByteToWideChar(Gb18030CodePage, flags, data, static_cast<int>(size), nullptr, 0);
    }
    if (count <= 0) {
        return false;
    }
    text.resize(static_cast<std::size_t>(count));
    return MultiByteToWideChar(Gb18030CodePage, flags, data, static_cast<int>(size),
        text.data(), count) == count;
}

bool IsDigit(wchar_t character) {
    return character >= L'0' && character <= L'9';
}

bool IsSpace(wchar_t character) {
    return std::iswspace(character) != 0;
}

bool TryFindOffset(const std::wstring& content, int& offset) {
    for (std::size_t open = 0; open < content.size(); ++open) {
        constexpr wchar_t Name[] = L"offset:";
        constexpr std::size_t NameLength = 7;
        if (content[open] != L'[' || content.size() - open < NameLength + 2) {
            continue;
        }
        bool matches = true;
        for (std::size_t index = 0; index < NameLength; ++index) {
            const wchar_t left = content[open + 1 + index];
            const wchar_t right = Name[index];
            if (std::towlower(left) != std::towlower(right)) {
                matches = false;
                break;
            }
        }
        if (!matches) {
            continue;
        }
        std::size_t cursor = open + 1 + NameLength;
        while (cursor < content.size() && IsSpace(content[cursor])) {
            ++cursor;
        }
        bool negative = false;
        if (cursor < content.size() && (content[cursor] == L'+' || content[cursor] == L'-')) {
            negative = content[cursor] == L'-';
            ++cursor;
        }
        const std::size_t digitsBegin = cursor;
        unsigned long long value = 0;
        const unsigned long long limit = negative ? 2147483648ULL : 2147483647ULL;
        bool overflow = false;
        while (cursor < content.size() && IsDigit(content[cursor])) {
            const unsigned int digit = static_cast<unsigned int>(content[cursor] - L'0');
            if (value > (limit - digit) / 10ULL) {
                overflow = true;
            } else if (!overflow) {
                value = value * 10ULL + digit;
            }
            ++cursor;
        }
        if (cursor == digitsBegin) {
            continue;
        }
        while (cursor < content.size() && IsSpace(content[cursor])) {
            ++cursor;
        }
        if (cursor >= content.size() || content[cursor] != L']') {
            continue;
        }
        if (overflow) {
            offset = 0;
        } else {
            const long long signedValue = negative ? -static_cast<long long>(value) :
                static_cast<long long>(value);
            offset = static_cast<int>(signedValue);
        }
        return true;
    }
    return false;
}

struct TimeTag {
    std::size_t begin = 0;
    std::size_t end = 0;
    double time = 0.0;
    bool valid = false;
};

bool ParseTimeTag(const std::wstring& line, std::size_t open, TimeTag& tag) {
    std::size_t cursor = open + 1;
    int minutes = 0;
    int minuteDigits = 0;
    while (cursor < line.size() && IsDigit(line[cursor]) && minuteDigits < 3) {
        minutes = minutes * 10 + (line[cursor] - L'0');
        ++cursor;
        ++minuteDigits;
    }
    if (minuteDigits == 0 || cursor >= line.size() || line[cursor] != L':') {
        return false;
    }
    ++cursor;

    int seconds = 0;
    int secondDigits = 0;
    while (cursor < line.size() && IsDigit(line[cursor]) && secondDigits < 2) {
        seconds = seconds * 10 + (line[cursor] - L'0');
        ++cursor;
        ++secondDigits;
    }
    if (secondDigits == 0) {
        return false;
    }

    int fraction = 0;
    int fractionScale = 1;
    if (cursor < line.size() && line[cursor] == L'.') {
        ++cursor;
        int fractionDigits = 0;
        while (cursor < line.size() && IsDigit(line[cursor]) && fractionDigits < 3) {
            fraction = fraction * 10 + (line[cursor] - L'0');
            fractionScale *= 10;
            ++cursor;
            ++fractionDigits;
        }
        if (fractionDigits == 0) {
            return false;
        }
    }
    if (cursor >= line.size() || line[cursor] != L']') {
        return false;
    }

    tag.begin = open;
    tag.end = cursor + 1;
    tag.time = minutes * 60.0 + seconds + static_cast<double>(fraction) / fractionScale;
    tag.valid = seconds < 60;
    return true;
}

std::wstring Trim(std::wstring value) {
    const auto begin = std::find_if_not(value.begin(), value.end(), IsSpace);
    const auto end = std::find_if_not(value.rbegin(), value.rend(), IsSpace).base();
    if (begin >= end) {
        return {};
    }
    return std::wstring(begin, end);
}

} // namespace

std::wstring LrcPathForTrack(const std::wstring& audioPath) {
    const std::size_t separator = audioPath.find_last_of(L"\\/");
    const std::size_t dot = audioPath.find_last_of(L'.');
    const std::size_t extension = dot == std::wstring::npos ||
        (separator != std::wstring::npos && dot < separator + 1) ? audioPath.size() : dot;
    return audioPath.substr(0, extension) + L".lrc";
}

std::vector<LrcLine> LoadForTrack(const std::wstring& audioPath) {
    return audioPath.empty() ? std::vector<LrcLine>{} : LoadFile(LrcPathForTrack(audioPath));
}

std::vector<LrcLine> LoadFile(const std::wstring& lrcPath) {
    try {
        std::vector<char> bytes;
        if (!ReadFileBytes(lrcPath, bytes)) {
            return {};
        }
        std::wstring content;
        if (!DecodeUtf8(bytes.data(), bytes.size(), content) &&
            !DecodeGb18030(bytes.data(), bytes.size(), content)) {
            return {};
        }
        return Parse(content);
    } catch (...) {
        return {};
    }
}

std::vector<LrcLine> Parse(const std::wstring& content) {
    try {
        int offset = 0;
        TryFindOffset(content, offset);
        std::vector<LrcLine> lines;
        std::size_t lineBegin = 0;
        while (lineBegin < content.size()) {
            const std::size_t lineEnd = content.find_first_of(L"\r\n", lineBegin);
            const std::size_t length = lineEnd == std::wstring::npos ? content.size() - lineBegin :
                lineEnd - lineBegin;
            const std::wstring sourceLine = content.substr(lineBegin, length);
            lineBegin = lineEnd == std::wstring::npos ? content.size() : lineEnd + 1;
            if (sourceLine.empty()) {
                continue;
            }

            std::vector<TimeTag> tags;
            for (std::size_t cursor = 0; cursor < sourceLine.size();) {
                TimeTag tag;
                if (sourceLine[cursor] == L'[' && ParseTimeTag(sourceLine, cursor, tag)) {
                    tags.push_back(tag);
                    cursor = tag.end;
                } else {
                    ++cursor;
                }
            }
            if (tags.empty()) {
                continue;
            }

            std::wstring text;
            std::size_t copiedThrough = 0;
            for (const TimeTag& tag : tags) {
                text.append(sourceLine, copiedThrough, tag.begin - copiedThrough);
                copiedThrough = tag.end;
            }
            text.append(sourceLine, copiedThrough, std::wstring::npos);
            text = Trim(std::move(text));
            if (text.empty()) {
                continue;
            }

            for (const TimeTag& tag : tags) {
                if (!tag.valid) {
                    continue;
                }
                lines.push_back(LrcLine{ (std::max)(0.0, tag.time + offset / 1000.0), text });
            }
        }
        std::stable_sort(lines.begin(), lines.end(), [](const LrcLine& left, const LrcLine& right) {
            return left.timeSeconds < right.timeSeconds;
        });
        return lines;
    } catch (...) {
        return {};
    }
}

int CurrentIndex(const std::vector<LrcLine>& lines, double position) {
    int low = 0;
    int high = static_cast<int>(lines.size()) - 1;
    int result = -1;
    while (low <= high) {
        const int middle = low + (high - low) / 2;
        if (lines[static_cast<std::size_t>(middle)].timeSeconds <= position) {
            result = middle;
            low = middle + 1;
        } else {
            high = middle - 1;
        }
    }
    return result;
}

} // namespace lockking::LrcReader
