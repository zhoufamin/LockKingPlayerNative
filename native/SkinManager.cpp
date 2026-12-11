#include "SkinManager.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>
#include <vector>

#include "CoreApi.h"

namespace lockking {
namespace {

std::wstring FileNameOfModule() {
    wchar_t modulePath[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(AppInstance(), modulePath, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return {};
    }
    return std::wstring(modulePath, length);
}

bool SameTextIgnoreCase(const std::wstring& left, const std::wstring& right) {
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
}

std::wstring TrimIniText(const std::wstring& value) {
    std::size_t first = 0;
    std::size_t last = value.size();
    while (first < last && (value[first] == L' ' || value[first] == L'\t' ||
        value[first] == L'\r' || value[first] == L'\n')) {
        ++first;
    }
    while (last > first && (value[last - 1] == L' ' || value[last - 1] == L'\t' ||
        value[last - 1] == L'\r' || value[last - 1] == L'\n')) {
        --last;
    }
    return value.substr(first, last - first);
}

std::wstring DecodeIniText(const std::string& raw) {
    if (raw.size() >= 2 && static_cast<unsigned char>(raw[0]) == 0xff &&
        static_cast<unsigned char>(raw[1]) == 0xfe) {
        std::wstring text;
        text.reserve((raw.size() - 2) / 2);
        for (std::size_t index = 2; index + 1 < raw.size(); index += 2) {
            const std::uint16_t code = static_cast<std::uint16_t>(
                static_cast<unsigned char>(raw[index]) |
                (static_cast<std::uint16_t>(static_cast<unsigned char>(raw[index + 1])) << 8));
            text.push_back(static_cast<wchar_t>(code));
        }
        return text;
    }
    if (raw.size() >= 2 && static_cast<unsigned char>(raw[0]) == 0xfe &&
        static_cast<unsigned char>(raw[1]) == 0xff) {
        std::wstring text;
        text.reserve((raw.size() - 2) / 2);
        for (std::size_t index = 2; index + 1 < raw.size(); index += 2) {
            const std::uint16_t code = static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(static_cast<unsigned char>(raw[index])) << 8) |
                static_cast<unsigned char>(raw[index + 1]));
            text.push_back(static_cast<wchar_t>(code));
        }
        return text;
    }
    const int utf8Length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.c_str(),
        static_cast<int>(raw.size()), nullptr, 0);
    if (utf8Length > 0) {
        std::wstring text(static_cast<std::size_t>(utf8Length), L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.c_str(),
            static_cast<int>(raw.size()), &text[0], utf8Length);
        // UTF-8 BOM 解码后会成为行首 U+FEFF，需去掉，否则 [Skin] 节无法识别。
        if (!text.empty() && text.front() == L'\xfeff') {
            text.erase(text.begin());
        }
        return text;
    }
    const int ansiLength = MultiByteToWideChar(CP_ACP, 0, raw.c_str(),
        static_cast<int>(raw.size()), nullptr, 0);
    if (ansiLength <= 0) {
        return {};
    }
    std::wstring text(static_cast<std::size_t>(ansiLength), L'\0');
    MultiByteToWideChar(CP_ACP, 0, raw.c_str(), static_cast<int>(raw.size()),
        &text[0], ansiLength);
    return text;
}

// 自行解析 UTF-8/UTF-16 skin.ini，避免 Windows 私有 INI API 在无 BOM 文件中
// 按本地 ANSI(GBK) 解码，把中文皮肤名读成乱码。
std::wstring ReadSkinIniValue(const std::filesystem::path& file, const std::wstring& section,
    const std::wstring& key, const std::wstring& fallback) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        return fallback;
    }
    const std::string raw((std::istreambuf_iterator<char>(stream)),
        std::istreambuf_iterator<char>());
    const std::wstring text = DecodeIniText(raw);
    bool inSection = false;
    std::size_t position = 0;
    while (position < text.size()) {
        std::size_t end = text.find(L'\n', position);
        if (end == std::wstring::npos) {
            end = text.size();
        }
        std::wstring line = TrimIniText(text.substr(position, end - position));
        position = end + 1;
        if (line.empty() || line[0] == L';' || line[0] == L'#') {
            continue;
        }
        if (line.front() == L'[' && line.back() == L']') {
            inSection = SameTextIgnoreCase(TrimIniText(line.substr(1, line.size() - 2)), section);
            continue;
        }
        if (!inSection) {
            continue;
        }
        const std::size_t equals = line.find(L'=');
        if (equals == std::wstring::npos ||
            !SameTextIgnoreCase(TrimIniText(line.substr(0, equals)), key)) {
            continue;
        }
        std::wstring value = TrimIniText(line.substr(equals + 1));
        if (value.size() >= 2 && ((value.front() == L'"' && value.back() == L'"') ||
            (value.front() == L'\'' && value.back() == L'\''))) {
            value = value.substr(1, value.size() - 2);
        }
        return value.empty() ? fallback : value;
    }
    return fallback;
}

#ifdef LOCKKING_EMBED_SKINS
namespace {

constexpr WORD kEmbeddedSkinPackId = 1000;

std::uint32_t ReadPackU32(const std::vector<unsigned char>& data, std::size_t& position) {
    if (position + 4 > data.size()) {
        position = data.size();
        return 0;
    }
    const std::uint32_t value =
        static_cast<std::uint32_t>(data[position]) |
        (static_cast<std::uint32_t>(data[position + 1]) << 8) |
        (static_cast<std::uint32_t>(data[position + 2]) << 16) |
        (static_cast<std::uint32_t>(data[position + 3]) << 24);
    position += 4;
    return value;
}

std::wstring ReadPackString(const std::vector<unsigned char>& data, std::size_t& position) {
    const std::uint32_t length = ReadPackU32(data, position);
    const std::size_t byteLength = static_cast<std::size_t>(length) * 2;
    if (position + byteLength > data.size()) {
        position = data.size();
        return {};
    }
    const std::wstring text(reinterpret_cast<const wchar_t*>(data.data() + position), length);
    position += byteLength;
    return text;
}

// 绿色版启动时把 EXE 内嵌的皮肤包释放到临时目录，后续仍沿用成熟的
// 文件加载路径（skin.ini / BMP 解析），既做到单文件分发又不牺牲兼容性。
std::wstring EmbeddedSkinsRoot() {
    static std::wstring root;
    if (!root.empty()) {
        return root;
    }
    HINSTANCE instance = AppInstance();
    HRSRC resource = FindResourceW(instance,
        MAKEINTRESOURCEW(kEmbeddedSkinPackId), RT_RCDATA);
    if (resource == nullptr) {
        return {};
    }
    HGLOBAL loaded = LoadResource(instance, resource);
    const DWORD size = SizeofResource(instance, resource);
    const void* locked = loaded != nullptr ? LockResource(loaded) : nullptr;
    if (locked == nullptr || size < 8) {
        return {};
    }
    const auto* begin = static_cast<const unsigned char*>(locked);
    const std::vector<unsigned char> data(begin, begin + size);
    if (data[0] != 'L' || data[1] != 'K' || data[2] != 'S' || data[3] != '1') {
        return {};
    }

    // 包格式：LKS1(4) + 皮肤数量 u32(4) + 每套皮肤数据。皮肤数量在 offset 4。
    std::size_t position = 4;
    const std::uint32_t skinCount = ReadPackU32(data, position);
    wchar_t tempPath[MAX_PATH]{};
    if (GetTempPathW(MAX_PATH, tempPath) == 0) {
        return {};
    }
    root = (std::filesystem::path(tempPath) / L"LockKingPlayerEmbeddedSkins").wstring();
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root, error);
    if (error) {
        root.clear();
        return {};
    }

    for (std::uint32_t index = 0; index < skinCount && position < data.size(); ++index) {
        const std::wstring id = ReadPackString(data, position);
        const std::wstring display = ReadPackString(data, position);
        (void)display;
        const std::uint32_t fileCount = ReadPackU32(data, position);
        if (id.empty()) {
            break;
        }
        const std::filesystem::path directory = std::filesystem::path(root) / id;
        std::filesystem::create_directories(directory, error);
        if (error) {
            break;
        }
        for (std::uint32_t file = 0; file < fileCount && position < data.size(); ++file) {
            const std::wstring fileName = ReadPackString(data, position);
            const std::uint32_t length = ReadPackU32(data, position);
            if (position + length > data.size()) {
                break;
            }
            std::ofstream output(directory / fileName, std::ios::binary);
            if (output) {
                output.write(reinterpret_cast<const char*>(data.data() + position), length);
            }
            position += length;
        }
    }
    return root;
}

} // namespace
#endif

std::uint16_t ReadU16(const std::vector<unsigned char>& bytes, std::size_t at) {
    return static_cast<std::uint16_t>(bytes[at] | (bytes[at + 1] << 8));
}

std::uint32_t ReadU32(const std::vector<unsigned char>& bytes, std::size_t at) {
    return static_cast<std::uint32_t>(bytes[at]) |
        (static_cast<std::uint32_t>(bytes[at + 1]) << 8) |
        (static_cast<std::uint32_t>(bytes[at + 2]) << 16) |
        (static_cast<std::uint32_t>(bytes[at + 3]) << 24);
}

// 直接解析 BMP 文件并通过 CreateDIBSection 构造 32 位位图。
// 不能依赖 LoadImageW：带 BITMAPV4/V5 头或 alpha 掩码的 BMP 在部分系统上
// 会加载失败或丢失 alpha 通道，导致透明按钮完全不显示。
bool LoadAlphaBmp(const std::filesystem::path& file, HBITMAP& handle, int& width, int& height) {
    handle = nullptr;
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        return false;
    }
    const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(stream)),
        std::istreambuf_iterator<char>());
    if (bytes.size() < 54 || bytes[0] != 'B' || bytes[1] != 'M') {
        return false;
    }
    const std::uint32_t pixelOffset = ReadU32(bytes, 10);
    const std::uint32_t infoSize = ReadU32(bytes, 14);
    if (infoSize < 40 || pixelOffset + 4 > bytes.size()) {
        return false;
    }
    const std::int32_t rawWidth = static_cast<std::int32_t>(ReadU32(bytes, 18));
    const std::int32_t rawHeight = static_cast<std::int32_t>(ReadU32(bytes, 22));
    const std::uint16_t bitCount = ReadU16(bytes, 28);
    if (bitCount != 32 || rawWidth <= 0 || rawHeight == 0) {
        return false;
    }
    const bool bottomUp = rawHeight > 0;
    const int w = static_cast<int>(rawWidth);
    const int h = rawHeight > 0 ? rawHeight : -rawHeight;
    const std::size_t needed = pixelOffset + static_cast<std::size_t>(w) * h * 4;
    if (needed > bytes.size()) {
        return false;
    }

    BITMAPV5HEADER header{};
    header.bV5Size = sizeof(header);
    header.bV5Width = w;
    header.bV5Height = bottomUp ? h : -h;
    header.bV5Planes = 1;
    header.bV5BitCount = 32;
    header.bV5Compression = BI_BITFIELDS;
    header.bV5RedMask = 0x00FF0000;
    header.bV5GreenMask = 0x0000FF00;
    header.bV5BlueMask = 0x000000FF;
    header.bV5AlphaMask = 0xFF000000;

    HDC screen = GetDC(nullptr);
    if (screen == nullptr) {
        return false;
    }
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(screen, reinterpret_cast<BITMAPINFO*>(&header),
        DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (bitmap == nullptr || bits == nullptr) {
        if (bitmap != nullptr) {
            DeleteObject(bitmap);
        }
        return false;
    }

    // 文件像素为 BGRA、非预乘；AlphaBlend(AC_SRC_ALPHA) 要求预乘 alpha，
    // 这里转换一次，避免半透明边缘出现亮边。CreateDIBSection 的缓冲区
    // 与 BMP 一样是自底向上，逐行直接拷贝即可保持方向一致。
    const unsigned char* source = bytes.data() + pixelOffset;
    unsigned char* target = static_cast<unsigned char*>(bits);
    const std::size_t pixels = static_cast<std::size_t>(w) * h;
    for (std::size_t index = 0; index < pixels; ++index) {
        const unsigned char b = source[index * 4];
        const unsigned char g = source[index * 4 + 1];
        const unsigned char r = source[index * 4 + 2];
        const unsigned char a = source[index * 4 + 3];
        target[index * 4] = static_cast<unsigned char>(b * a / 255);
        target[index * 4 + 1] = static_cast<unsigned char>(g * a / 255);
        target[index * 4 + 2] = static_cast<unsigned char>(r * a / 255);
        target[index * 4 + 3] = a;
    }
    handle = bitmap;
    width = w;
    height = h;
    return true;
}

bool IsAlphaBmp(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        return false;
    }
    unsigned char header[30]{};
    stream.read(reinterpret_cast<char*>(header), sizeof(header));
    if (stream.gcount() < static_cast<std::streamsize>(sizeof(header)) ||
        header[0] != 'B' || header[1] != 'M') {
        return false;
    }
    // BITMAPINFOHEADER 偏移 28 处是 biBitCount；按小端直接读出，无需再构造 vector。
    return (header[28] | (header[29] << 8)) == 32;
}

bool ParseSkinColor(const std::wstring& value, COLORREF& color) {
    if (value.empty()) {
        return false;
    }
    const std::wstring numbers = value[0] == L'#' ? value.substr(1) : value;
    if (numbers.find(L',') != std::wstring::npos) {
        int channels[3]{};
        const wchar_t* cursor = numbers.c_str();
        for (int index = 0; index < 3; ++index) {
            wchar_t* end = nullptr;
            unsigned long parsed = wcstoul(cursor, &end, 10);
            if (cursor == end || parsed > 255) {
                return false;
            }
            channels[index] = static_cast<int>(parsed);
            cursor = end;
            if (index < 2) {
                if (*cursor != L',') {
                    return false;
                }
                ++cursor;
            }
        }
        color = RGB(channels[0], channels[1], channels[2]);
        return true;
    }
    std::wstring hex = numbers;
    if (hex.size() >= 2 && hex[0] == L'0' && (hex[1] == L'x' || hex[1] == L'X')) {
        hex = hex.substr(2);
    }
    if (hex.size() == 8) {
        hex = hex.substr(2);
    }
    if (hex.size() != 6) {
        return false;
    }
    int channels[3]{};
    for (int index = 0; index < 3; ++index) {
        const std::wstring byte = hex.substr(static_cast<std::size_t>(index) * 2, 2);
        wchar_t* end = nullptr;
        const unsigned long parsed = wcstoul(byte.c_str(), &end, 16);
        if (byte.c_str() == end || parsed > 255) {
            return false;
        }
        channels[index] = static_cast<int>(parsed);
    }
    color = RGB(channels[0], channels[1], channels[2]);
    return true;
}

} // namespace

namespace {

// 皮肤目录下的全部图片资源名（不含 .bmp）。背景与图标分开列出，
// Load 与 LoadIconsOnly 共用这两份清单，不再各自维护一份——
// 此前两处清单不一致，muted / mini_muted 就曾因此没有被加载。
constexpr const wchar_t* kBackgroundNames[] = {
    L"player_skin", L"mini_skin", L"playlist_skin", L"equalizer_skin", L"lyric_skin",
};

constexpr const wchar_t* kIconNames[] = {
    L"play", L"pause", L"stop", L"prev", L"next", L"mute", L"muted", L"open",
    L"browser", L"lyric", L"equalizer", L"playlist", L"minimize", L"minimode", L"exit", L"number",
    L"mini_play", L"mini_pause", L"mini_stop", L"mini_prev", L"mini_next",
    L"mini_mute", L"mini_muted", L"mini_minimize", L"mini_normal", L"mini_exit", L"mini_lyric",
    L"eq_enabled", L"eq_reset", L"ontop",
};

} // namespace

SkinManager::Image::Image(HBITMAP bitmap, int imageWidth, int imageHeight, bool alpha)
    : handle(bitmap), width(imageWidth), height(imageHeight), hasAlpha(alpha) {
}

SkinManager::Image::~Image() {
    Reset();
}

SkinManager::Image::Image(Image&& other) noexcept
    : handle(other.handle), width(other.width), height(other.height), hasAlpha(other.hasAlpha) {
    other.handle = nullptr;
    other.width = 0;
    other.height = 0;
    other.hasAlpha = false;
}

SkinManager::Image& SkinManager::Image::operator=(Image&& other) noexcept {
    if (this != &other) {
        Reset();
        handle = other.handle;
        width = other.width;
        height = other.height;
        hasAlpha = other.hasAlpha;
        other.handle = nullptr;
        other.width = 0;
        other.height = 0;
        other.hasAlpha = false;
    }
    return *this;
}

void SkinManager::Image::Reset() noexcept {
    if (handle != nullptr) {
        DeleteObject(handle);
        handle = nullptr;
    }
}

SkinManager::~SkinManager() {
    Unload();
}

const wchar_t* SkinManager::ClassicSkinId() {
    return L"经典界面";
}

std::wstring SkinManager::SkinsDirectory() {
#ifdef LOCKKING_EMBED_SKINS
    const std::wstring embedded = EmbeddedSkinsRoot();
    if (!embedded.empty()) {
        return embedded;
    }
#endif
    const std::wstring module = FileNameOfModule();
    if (module.empty()) {
        return {};
    }
    return (std::filesystem::path(module).parent_path() / L"skins").wstring();
}

std::vector<SkinManager::SkinInfo> SkinManager::AvailableSkins() {
    std::vector<SkinInfo> skins;
    skins.push_back(SkinInfo{ ClassicSkinId(), ClassicSkinId(), std::wstring() });

    const std::wstring root = SkinsDirectory();
    if (root.empty()) {
        return skins;
    }
    std::error_code error;
    std::filesystem::directory_iterator it(root, error);
    const std::filesystem::directory_iterator end;
    if (error) {
        return skins;
    }
    for (; it != end; it.increment(error)) {
        if (error) {
            break;
        }
        std::error_code entryError;
        if (!it->is_directory(entryError) || entryError) {
            continue;
        }
        const std::filesystem::path directory = it->path();
        if (!std::filesystem::is_regular_file(directory / L"player_skin.bmp", entryError) ||
            entryError) {
            continue;
        }
        if (!std::filesystem::is_regular_file(directory / L"mini_skin.bmp", entryError) ||
            entryError) {
            continue;
        }

        std::wstring name = directory.filename().wstring();
        const std::filesystem::path ini = directory / L"skin.ini";
        name = ReadSkinIniValue(ini, L"Skin", L"Name", name);
        if (name.empty()) {
            name = directory.filename().wstring();
        }
        skins.push_back(SkinInfo{ directory.filename().wstring(), name, directory.wstring() });
    }

    std::sort(skins.begin() + 1, skins.end(), [](const SkinInfo& left, const SkinInfo& right) {
        return CompareStringOrdinal(left.name.c_str(), -1, right.name.c_str(), -1, TRUE) ==
            CSTR_LESS_THAN;
    });
    return skins;
}

void SkinManager::Unload() {
    // Image 析构时释放 HBITMAP，清空容器即可。
    images_.clear();
    palette_ = Palette{};
    layout_ = Layout::Classic;
}

SkinManager::Layout SkinManager::ParseLayout(const std::wstring& text) {
    if (SameTextIgnoreCase(text, L"wide") || SameTextIgnoreCase(text, L"widescreen")) {
        return Layout::Wide;
    }
    if (SameTextIgnoreCase(text, L"vertical") || SameTextIgnoreCase(text, L"tall")) {
        return Layout::Vertical;
    }
    if (SameTextIgnoreCase(text, L"compact") || SameTextIgnoreCase(text, L"slim") ||
        SameTextIgnoreCase(text, L"bar")) {
        return Layout::Compact;
    }
    return Layout::Classic;
}

bool SkinManager::Load(const std::wstring& directory) {
    if (directory.empty() || SameTextIgnoreCase(directory, ClassicSkinId())) {
        Unload();
        currentDirectory_.clear();
        return true;
    }

    const std::filesystem::path chosen = ResolveDirectory(directory);
    if (chosen.empty()) {
        return false;
    }

    // 事务式加载：先把新皮肤读进临时集合，只有关键位图全部就绪才替换当前皮肤，
    // 避免切换到不完整/损坏的皮肤时把已有皮肤也一起卸载掉。
    Palette nextPalette;
    const std::filesystem::path ini = chosen / L"skin.ini";
    const auto readColor = [&ini](const wchar_t* key, COLORREF& target) {
        const std::wstring value = ReadSkinIniValue(ini, L"Skin", key, std::wstring());
        COLORREF parsed = target;
        if (ParseSkinColor(value, parsed)) {
            target = parsed;
        }
    };
    readColor(L"Accent", nextPalette.accent);
    readColor(L"AccentDim", nextPalette.accentDim);
    readColor(L"Text", nextPalette.text);
    readColor(L"Muted", nextPalette.muted);
    readColor(L"Border", nextPalette.border);
    readColor(L"Background", nextPalette.background);
    readColor(L"Screen", nextPalette.screen);
    readColor(L"TitleTop", nextPalette.titleTop);
    readColor(L"TitleBottom", nextPalette.titleBottom);
    readColor(L"BodyTop", nextPalette.bodyTop);
    readColor(L"BodyBottom", nextPalette.bodyBottom);

    std::map<std::wstring, Image> loaded;
    LoadImageGroup(chosen, kBackgroundNames, std::size(kBackgroundNames), loaded);
    LoadImageGroup(chosen, kIconNames, std::size(kIconNames), loaded);

    // 背景图缺一不可；缺少时 loaded 连同其中的位图一起析构，当前皮肤保持不变。
    if (loaded.find(L"player_skin") == loaded.end() || loaded.find(L"mini_skin") == loaded.end()) {
        return false;
    }

    Unload();
    images_ = std::move(loaded);
    palette_ = nextPalette;
    layout_ = ParseLayout(ReadSkinIniValue(ini, L"Skin", L"Layout", L"classic"));
    currentDirectory_ = chosen.wstring();
    return true;
}

void SkinManager::LoadImageGroup(const std::filesystem::path& directory, const wchar_t* const* names,
    std::size_t count, std::map<std::wstring, Image>& output) {
    for (std::size_t index = 0; index < count; ++index) {
        const std::wstring name = names[index];
        Image image;
        // 单张图片缺失或损坏只跳过这一张，不影响其余资源。
        if (LoadImageFile(directory / (name + L".bmp"), image)) {
            output[name] = std::move(image);
        }
    }
}

std::filesystem::path SkinManager::ResolveDirectory(const std::wstring& directory) {
    std::filesystem::path chosen(directory);
    if (!chosen.is_relative()) {
        return chosen;
    }
    const std::wstring root = SkinsDirectory();
    if (root.empty()) {
        return {};
    }
    return std::filesystem::path(root) / chosen;
}

bool SkinManager::LoadImageFile(const std::filesystem::path& file, Image& image) {
    HBITMAP bitmap = nullptr;
    int width = 0;
    int height = 0;
    bool hasAlpha = false;
    if (IsAlphaBmp(file)) {
        if (!LoadAlphaBmp(file, bitmap, width, height)) {
            return false;
        }
        hasAlpha = true;
    } else {
        bitmap = static_cast<HBITMAP>(LoadImageW(nullptr, file.c_str(), IMAGE_BITMAP,
            0, 0, LR_LOADFROMFILE | LR_CREATEDIBSECTION));
        if (bitmap == nullptr) {
            return false;
        }
        BITMAP info{};
        GetObjectW(bitmap, sizeof(info), &info);
        width = info.bmWidth;
        height = info.bmHeight;
        hasAlpha = info.bmBitsPixel == 32;
    }
    image = Image{ bitmap, width, height, hasAlpha };
    return true;
}

bool SkinManager::LoadIconsOnly(const std::wstring& directory) {
    if (directory.empty() || SameTextIgnoreCase(directory, ClassicSkinId())) {
        return false;
    }
    const std::filesystem::path chosen = ResolveDirectory(directory);
    if (chosen.empty()) {
        return false;
    }

    // 经典界面复用其他皮肤的同款按钮图标：只读图标位图，不读取背景、
    // 不更改调色板与款式，IsLoaded() 仍为 false，经典界面外观保持不变。
    std::map<std::wstring, Image> loaded;
    LoadImageGroup(chosen, kIconNames, std::size(kIconNames), loaded);
    if (loaded.empty()) {
        return false;
    }
    // 释放旧的仅图标资源，替换为新加载的图标。
    images_ = std::move(loaded);
    return true;
}

bool SkinManager::HasIcon(const wchar_t* name) const {
    return Find(name) != nullptr;
}

bool SkinManager::IsLoaded() const {
    return Find(L"player_skin") != nullptr && Find(L"mini_skin") != nullptr;
}

const std::wstring& SkinManager::CurrentDirectory() const noexcept {
    return currentDirectory_;
}

const SkinManager::Palette& SkinManager::CurrentPalette() const noexcept {
    return palette_;
}

SkinManager::Layout SkinManager::CurrentLayout() const noexcept {
    return layout_;
}

const SkinManager::Image* SkinManager::Find(const wchar_t* name) const {
    const auto found = images_.find(name);
    return found == images_.end() ? nullptr : &found->second;
}

bool SkinManager::DrawBackground(const wchar_t* name, HDC dc, const RECT& target) const {
    const Image* image = Find(name);
    if (image == nullptr || target.right <= target.left || target.bottom <= target.top) {
        return false;
    }
    HDC memory = CreateCompatibleDC(dc);
    if (memory == nullptr) {
        return false;
    }
    const HGDIOBJ old = SelectObject(memory, image->handle);
    SetStretchBltMode(dc, COLORONCOLOR);
    const BOOL result = StretchBlt(dc, target.left, target.top, target.right - target.left,
        target.bottom - target.top, memory, 0, 0, image->width, image->height, SRCCOPY);
    SelectObject(memory, old);
    DeleteDC(memory);
    return result != FALSE;
}

bool SkinManager::DrawRegion(const wchar_t* name, HDC dc, const RECT& target, const RECT& source) const {
    const Image* image = Find(name);
    if (image == nullptr || target.right <= target.left || target.bottom <= target.top) {
        return false;
    }
    HDC memory = CreateCompatibleDC(dc);
    if (memory == nullptr) {
        return false;
    }
    const HGDIOBJ old = SelectObject(memory, image->handle);
    SetStretchBltMode(dc, COLORONCOLOR);
    const BOOL result = StretchBlt(dc, target.left, target.top, target.right - target.left,
        target.bottom - target.top, memory, source.left, source.top,
        source.right - source.left, source.bottom - source.top, SRCCOPY);
    SelectObject(memory, old);
    DeleteDC(memory);
    return result != FALSE;
}

bool SkinManager::DrawFrame(const wchar_t* name, HDC dc, const RECT& target, int frame,
    int frameWidth, bool transparent) const {
    const Image* image = Find(name);
    if (image == nullptr || target.right <= target.left || target.bottom <= target.top) {
        return false;
    }
    if (frameWidth <= 0) {
        frameWidth = image->width / 4;
    }
    if (frameWidth <= 0 || frame < 0 || (frame + 1) * frameWidth > image->width) {
        return false;
    }
    HDC memory = CreateCompatibleDC(dc);
    if (memory == nullptr) {
        return false;
    }
    const HGDIOBJ old = SelectObject(memory, image->handle);
    SetStretchBltMode(dc, COLORONCOLOR);
    const int width = target.right - target.left;
    const int height = target.bottom - target.top;
    const int sourceX = frame * frameWidth;
    BOOL result = FALSE;
    if (image->hasAlpha) {
        // 真正带 alpha 通道的按钮：预乘 alpha 混合，透明区完全不覆盖
        // 下面的皮肤背景，边缘也没有洋红描边。
        BLENDFUNCTION blend{};
        blend.BlendOp = AC_SRC_OVER;
        blend.BlendFlags = 0;
        blend.SourceConstantAlpha = 255;
        blend.AlphaFormat = AC_SRC_ALPHA;
        result = AlphaBlend(dc, target.left, target.top, width, height,
            memory, sourceX, 0, frameWidth, image->height, blend);
    } else if (transparent) {
        // 兼容旧的洋红透明键皮肤。
        result = TransparentBlt(dc, target.left, target.top, width, height,
            memory, sourceX, 0, frameWidth, image->height, RGB(255, 0, 255));
    } else {
        result = StretchBlt(dc, target.left, target.top, width, height,
            memory, sourceX, 0, frameWidth, image->height, SRCCOPY);
    }
    SelectObject(memory, old);
    DeleteDC(memory);
    return result != FALSE;
}

} // namespace lockking
