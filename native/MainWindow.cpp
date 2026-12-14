#include "MainWindow.h"

#include <windowsx.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shellapi.h>
#include <winhttp.h>
#include <winver.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <deque>
#include <filesystem>
#include <initializer_list>
#include <mutex>
#include <numeric>
#include <system_error>
#include <thread>
#include <unordered_set>

#include <shobjidl.h>
#include <wrl/client.h>

#include "AudioConverter.h"
#include "CoreApi.h"
#include "MediaEnginePlayer.h"
#include "OnlineLyrics.h"
#include "SliderControl.h"
#include "Ui.h"
#include "resource.h"

namespace lockking {
namespace {

constexpr wchar_t AppTitle[] = L"开锁哥17787860873";
constexpr wchar_t WindowClass[] = L"LockKingPlayerNativeWindow";
constexpr wchar_t PanelWindowClass[] = L"LockKingPlayerNativePanelWindow";
constexpr UINT WmAppMediaEvent = WM_APP + 1;
constexpr UINT WmAppClearFocus = WM_APP + 2;
constexpr UINT WmAppTrayIcon = WM_APP + 3;
constexpr UINT WmAppConvertProgress = WM_APP + 10;
constexpr UINT WmAppConvertDone = WM_APP + 11;
constexpr UINT WmAppMediaLibraryChanged = WM_APP + 20;
constexpr UINT WmAppApplyMediaLibrary = WM_APP + 21;
constexpr UINT WmAppMetadataReady = WM_APP + 22;
constexpr UINT WmAppUpdateAvailable = WM_APP + 23;
constexpr UINT WmAppRestorePlaylistScroll = WM_APP + 24;
constexpr UINT WmAppOnlineLyricsReady = WM_APP + 25;
constexpr UINT WmAppOnlineLyricsSearch = WM_APP + 26;
constexpr int IdcUpdateDownload = 9201;
constexpr int IdcUpdateLater = 9202;
constexpr int IdcUpdateClose = 9203;
constexpr wchar_t UpdateButtonPreviousProperty[] = L"LockKingUpdateButtonPreviousProc";
constexpr wchar_t UpdateButtonHoverProperty[] = L"LockKingUpdateButtonHover";
constexpr int SeekRange = 1000;

// 不区分大小写的子串包含判断（用于播放列表搜索）。
bool ContainsIgnoreCase(const std::wstring& text, const std::wstring& query) {
    if (query.empty()) {
        return false;
    }
    std::wstring haystack = text;
    std::wstring needle = query;
    std::transform(haystack.begin(), haystack.end(), haystack.begin(),
        [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
    std::transform(needle.begin(), needle.end(), needle.begin(),
        [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
    return haystack.find(needle) != std::wstring::npos;
}
// 歌词候选匹配用的规范化文本：去首尾和连续空格并转小写。
std::wstring NormalizeLyricsKey(const std::wstring& value) {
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

// 去掉歌名中的括号内容（Live、DJ 版等后缀），用于判断两首歌名是否相近。
std::wstring StripBracketSuffix(const std::wstring& text) {
    std::wstring result;
    result.reserve(text.size());
    wchar_t closing = 0;
    for (wchar_t character : text) {
        if (closing != 0) {
            if (character == closing) {
                closing = 0;
            }
            continue;
        }
        switch (character) {
        case L'(':
            closing = L')';
            continue;
        case L'（':
            closing = L'）';
            continue;
        case L'[':
            closing = L']';
            continue;
        case L'【':
            closing = L'】';
            continue;
        case L'《':
            closing = L'》';
            continue;
        default:
            break;
        }
        result.push_back(character);
    }
    while (!result.empty() && std::iswspace(result.back()) != 0) {
        result.pop_back();
    }
    return result;
}

std::wstring LyricsTitleKey(const std::wstring& title) {
    return StripBracketSuffix(NormalizeLyricsKey(title));
}

// 歌名相近：完全一致，或一方包含另一方且长度不悬殊；
// 仅歌手相同的其它歌曲一律视为不相近。
bool LyricsTitlesRelated(const std::wstring& localKey, const std::wstring& candidateKey) {
    if (localKey.empty() || candidateKey.empty()) {
        return false;
    }
    if (localKey == candidateKey) {
        return true;
    }
    const std::wstring& shorter = localKey.size() <= candidateKey.size() ? localKey : candidateKey;
    const std::wstring& longer = localKey.size() <= candidateKey.size() ? candidateKey : localKey;
    if (shorter.size() < 2 || longer.find(shorter) == std::wstring::npos) {
        return false;
    }
    // 短名至少占长名一半长度，避免“爸”这类过短标题误配大量歌曲。
    return shorter.size() * 2 >= longer.size();
}

std::vector<std::wstring> SplitLyricsArtists(const std::wstring& artist) {
    std::vector<std::wstring> tokens;
    std::wstring current;
    const auto flush = [&tokens, &current] {
        const std::wstring token = NormalizeLyricsKey(current);
        if (!token.empty()) {
            tokens.push_back(token);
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

// 候选歌曲与当前曲目的匹配度：标题完全一致最高，其次标题包含，
// 再看歌手交集与时长接近程度，用于把最可能的版本排在搜索结果最前面。
int LyricsCandidateScore(const OnlineLyricsCandidate& candidate, const std::wstring& title,
    const std::wstring& artist, double durationSeconds) {
    int score = 0;
    const std::wstring localTitle = LyricsTitleKey(title);
    const std::wstring candidateTitle = LyricsTitleKey(candidate.title);
    if (!localTitle.empty() && !candidateTitle.empty()) {
        if (candidateTitle == localTitle) {
            score += 50;
        } else if (candidateTitle.find(localTitle) != std::wstring::npos ||
            localTitle.find(candidateTitle) != std::wstring::npos) {
            score += 25;
        }
    }
    const std::vector<std::wstring> localArtists = SplitLyricsArtists(artist);
    const std::vector<std::wstring> candidateArtists = SplitLyricsArtists(candidate.artist);
    if (!localArtists.empty() && !candidateArtists.empty()) {
        int matched = 0;
        for (const std::wstring& name : localArtists) {
            if (std::find(candidateArtists.begin(), candidateArtists.end(), name) !=
                candidateArtists.end()) {
                ++matched;
            }
        }
        if (matched == static_cast<int>(localArtists.size())) {
            score += 35;
        } else if (matched > 0) {
            score += 15;
        }
    }
    if (durationSeconds > 0.0 && candidate.durationSeconds > 0.0) {
        const double difference = std::abs(candidate.durationSeconds - durationSeconds);
        if (difference <= 2.0) {
            score += 20;
        } else if (difference <= 5.0) {
            score += 15;
        } else if (difference <= 10.0) {
            score += 8;
        } else if (difference > 30.0) {
            score -= 10;
        }
    }
    return score;
}

// 视觉效果使用的伪随机数（0..1），同一输入结果稳定。
float VisualHash(int value, int seed) {
    std::uint32_t hash = static_cast<std::uint32_t>(value) * 374761393u +
        static_cast<std::uint32_t>(seed) * 668265263u;
    hash = (hash ^ (hash >> 13)) * 1274126177u;
    hash ^= hash >> 16;
    return static_cast<float>(hash & 0xFFFFu) / 65535.0f;
}

constexpr COLORREF ChromeColor = RGB(7, 30, 52);
constexpr COLORREF TitleIconColor = RGB(102, 220, 255);
constexpr COLORREF PanelColor = RGB(10, 36, 59);
constexpr COLORREF PanelTitleColor = RGB(15, 45, 72);
constexpr COLORREF PanelBorderColor = RGB(43, 83, 113);

// 颜色派生：amount>0 向白提亮，amount<0 向黑压暗；用于从皮肤主色生成网格线等辅色。
COLORREF ShadeColor(COLORREF color, double amount) {
    const auto channel = [amount](int value) -> int {
        const double result = amount >= 0
            ? value + (255 - value) * amount
            : value * (1.0 + amount);
        return (std::min)(255, (std::max)(0, static_cast<int>(result + 0.5)));
    };
    return RGB(channel(GetRValue(color)), channel(GetGValue(color)), channel(GetBValue(color)));
}
// 两色线性混合，t=0 取 a，t=1 取 b。
COLORREF BlendColors(COLORREF a, COLORREF b, double t) {
    const auto mix = [t](int av, int bv) -> int {
        return static_cast<int>(av * (1.0 - t) + bv * t + 0.5);
    };
    return RGB(mix(GetRValue(a), GetRValue(b)),
        mix(GetGValue(a), GetGValue(b)), mix(GetBValue(a), GetBValue(b)));
}

// 款式布局工厂：每套款式给出完全不同的窗口尺寸与控件排布，
// 让皮肤切换时界面结构真正改变，而不只是换配色。
SkinLayoutSpec MakeClassicLayout() {
    SkinLayoutSpec s;
    s.width = 270; s.height = 168; s.miniWidth = 200; s.miniHeight = 25; s.titleHeight = 24;
    s.brand = { 32, 4, 127, 20 };
    s.screen = { 7, 27, 263, 110 };
    s.info = { 13, 32, 258, 46 };
    s.visual = { 13, 51, 164, 106 };
    s.timeArea = { 168, 47, 258, 78 };   // 右侧大号字体时间区
    s.remaining = { 170, 80, 258, 93 };
    s.status = { 170, 94, 258, 106 };
    s.addFolder = { 131, 4, 148, 23 };
    s.lyrics = { 150, 4, 167, 23 };
    s.equalizer = { 169, 4, 186, 23 };
    s.list = { 188, 4, 205, 23 };
    s.minimize = { 212, 4, 229, 23 };
    s.miniMode = { 230, 4, 247, 23 };
    s.close = { 248, 4, 265, 23 };
    s.seek = { 5, 114, 265, 125 };
    s.play = { 12, 129, 44, 161 };
    s.stop = { 50, 135, 72, 157 };
    s.prev = { 76, 135, 98, 157 };
    s.next = { 102, 135, 124, 157 };
    s.mute = { 128, 135, 150, 157 };
    s.volume = { 158, 138, 258, 151 };
    s.mPlay = { 26, 3, 45, 23 }; s.mStop = { 48, 5, 64, 21 };
    s.mPrev = { 70, 5, 86, 21 }; s.mNext = { 89, 5, 105, 21 }; s.mMute = { 111, 5, 127, 21 };
    s.mMinimize = { 174, 1, 186, 11 }; s.mClose = { 186, 1, 198, 11 };
    s.mMiniButton = { 174, 12, 186, 22 }; s.mLyricsButton = { 186, 12, 198, 22 };
    s.mVisual = { 133, 2, 173, 23 };
    return s;
}

// 宽屏款：屏幕更宽、显示区一分为二（左频谱 / 右信息），窗口 340x180。
SkinLayoutSpec MakeWideLayout() {
    SkinLayoutSpec s;
    s.width = 340; s.height = 180; s.miniWidth = 240; s.miniHeight = 28; s.titleHeight = 26;
    s.brand = { 36, 5, 150, 23 };
    s.screen = { 8, 30, 332, 124 };
    s.info = { 176, 36, 328, 54 };
    s.visual = { 12, 58, 168, 120 };
    s.timeArea = { 0, 58, 328, 72 };
    s.remaining = { 176, 76, 328, 88 };
    s.status = { 176, 92, 328, 106 };
    s.addFolder = { 196, 5, 214, 24 };
    s.lyrics = { 216, 5, 234, 24 };
    s.equalizer = { 236, 5, 254, 24 };
    s.list = { 256, 5, 274, 24 };
    s.minimize = { 282, 5, 300, 24 };
    s.miniMode = { 302, 5, 320, 24 };
    s.close = { 322, 5, 340, 24 };
    s.seek = { 6, 130, 334, 141 };
    s.play = { 12, 146, 50, 176 };
    s.stop = { 56, 151, 80, 172 };
    s.prev = { 88, 151, 112, 172 };
    s.next = { 120, 151, 144, 172 };
    s.mute = { 152, 151, 176, 172 };
    s.volume = { 186, 154, 330, 168 };
    s.mPlay = { 30, 4, 52, 25 }; s.mStop = { 56, 7, 74, 23 };
    s.mPrev = { 80, 7, 98, 23 }; s.mNext = { 104, 7, 122, 23 }; s.mMute = { 128, 7, 146, 23 };
    s.mMinimize = { 204, 2, 218, 13 }; s.mClose = { 220, 2, 234, 13 };
    s.mMiniButton = { 204, 15, 218, 26 }; s.mLyricsButton = { 220, 15, 234, 26 };
    s.mVisual = { 152, 3, 200, 25 };
    return s;
}

// 竖版款：屏幕在上、按钮网格在下，窗口 210x300。
SkinLayoutSpec MakeVerticalLayout() {
    SkinLayoutSpec s;
    s.width = 210; s.height = 300; s.miniWidth = 200; s.miniHeight = 25; s.titleHeight = 24;
    s.brand = { 32, 4, 120, 20 };
    s.screen = { 7, 27, 203, 152 };
    s.info = { 10, 32, 200, 46 };
    s.visual = { 10, 52, 200, 120 };
    s.timeArea = { 0, 60, 200, 74 };
    s.remaining = { 108, 128, 200, 142 };
    s.status = { 108, 140, 200, 150 };
    s.addFolder = { 96, 4, 113, 23 };
    s.lyrics = { 114, 4, 131, 23 };
    s.equalizer = { 132, 4, 149, 23 };
    s.list = { 150, 4, 167, 23 };
    s.minimize = { 168, 4, 185, 23 };
    s.miniMode = { 168, 27, 185, 46 };
    s.close = { 186, 4, 203, 23 };
    s.seek = { 6, 158, 204, 169 };
    // 竖版：主播放键大按钮居中，其余五键两行网格。
    s.play = { 80, 176, 130, 226 };
    s.prev = { 14, 182, 70, 220 };
    s.next = { 140, 182, 196, 220 };
    s.stop = { 14, 232, 70, 268 };
    s.mute = { 140, 232, 196, 268 };
    s.volume = { 30, 276, 180, 292 };
    s.mPlay = { 26, 3, 45, 23 }; s.mStop = { 48, 5, 64, 21 };
    s.mPrev = { 70, 5, 86, 21 }; s.mNext = { 89, 5, 105, 21 }; s.mMute = { 111, 5, 127, 21 };
    s.mMinimize = { 174, 1, 186, 11 }; s.mClose = { 186, 1, 198, 11 };
    s.mMiniButton = { 174, 12, 186, 22 }; s.mLyricsButton = { 186, 12, 198, 22 };
    s.mVisual = { 133, 2, 173, 23 };
    return s;
}

// 紧凑条款：扁平长条、标题栏极窄，窗口 320x96。
SkinLayoutSpec MakeCompactLayout() {
    SkinLayoutSpec s;
    s.width = 320; s.height = 96; s.miniWidth = 200; s.miniHeight = 25; s.titleHeight = 18;
    s.brand = { 30, 2, 110, 16 };
    s.screen = { 6, 20, 314, 58 };
    s.info = { 10, 22, 150, 36 };
    s.visual = { 10, 36, 150, 56 };
    s.timeArea = { 0, 26, 310, 40 };
    s.remaining = { 160, 24, 310, 38 };
    s.status = { 160, 40, 310, 54 };
    s.addFolder = { 150, 2, 165, 18 };
    s.lyrics = { 166, 2, 181, 18 };
    s.equalizer = { 182, 2, 197, 18 };
    s.list = { 198, 2, 213, 18 };
    s.minimize = { 272, 2, 289, 18 };
    s.miniMode = { 290, 2, 307, 18 };
    s.close = { 308, 2, 320, 18 };
    s.seek = { 6, 62, 314, 71 };
    s.play = { 10, 74, 38, 94 };
    s.stop = { 42, 77, 62, 92 };
    s.prev = { 66, 77, 86, 92 };
    s.next = { 90, 77, 110, 92 };
    s.mute = { 114, 77, 134, 92 };
    s.volume = { 142, 79, 310, 91 };
    s.mPlay = { 26, 3, 45, 23 }; s.mStop = { 48, 5, 64, 21 };
    s.mPrev = { 70, 5, 86, 21 }; s.mNext = { 89, 5, 105, 21 }; s.mMute = { 111, 5, 127, 21 };
    s.mMinimize = { 174, 1, 186, 11 }; s.mClose = { 186, 1, 198, 11 };
    s.mMiniButton = { 174, 12, 186, 22 }; s.mLyricsButton = { 186, 12, 198, 22 };
    s.mVisual = { 133, 2, 173, 23 };
    return s;
}

SkinLayoutSpec MakeLayout(SkinManager::Layout layout) {
    switch (layout) {
    case SkinManager::Layout::Wide: return MakeWideLayout();
    case SkinManager::Layout::Vertical: return MakeVerticalLayout();
    case SkinManager::Layout::Compact: return MakeCompactLayout();
    case SkinManager::Layout::Classic:
    default: return MakeClassicLayout();
    }
}

struct EqualizerPreset {
    const wchar_t* name;
    std::array<float, MediaEnginePlayer::EqualizerBandCount> gains;
};

const std::array<EqualizerPreset, 12> EqualizerPresets = { {
    { L"自定义", { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    { L"开锁哥推荐", { 3, 2, 1, 0, -1, 0, 1, 2, 3, 3 } },
    { L"原始（平坦）", { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    { L"流行", { -1, 0, 1, 3, 4, 3, 1, 0, 0, 1 } },
    { L"摇滚", { 4, 3, 2, 1, 0, 1, 2, 3, 4, 4 } },
    { L"古典", { 1, 0, 0, 0, 0, 0, -2, -2, -2, -3 } },
    { L"爵士", { 3, 2, 1, 2, -1, -1, 0, 1, 2, 3 } },
    { L"人声", { -2, -1, 0, 2, 4, 4, 3, 2, 1, 0 } },
    { L"低音增强", { 6, 5, 4, 3, 2, 1, 0, 0, 0, 0 } },
    { L"高音增强", { 0, 0, 0, 0, 0, 1, 2, 4, 5, 6 } },
    { L"柔和", { -1, -1, 0, 1, 2, 1, 0, -1, -2, -2 } },
    { L"现场", { 2, 1, 0, 0, -1, -1, 0, 1, 2, 2 } }
} };

UINT GetSystemDpiSafe() {
    using GetDpi = UINT(WINAPI*)();
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    const auto getDpi = user32 != nullptr
        ? reinterpret_cast<GetDpi>(GetProcAddress(user32, "GetDpiForSystem")) : nullptr;
    if (getDpi != nullptr) {
        return getDpi();
    }
    HDC screen = GetDC(nullptr);
    const UINT dpi = screen != nullptr ? static_cast<UINT>(GetDeviceCaps(screen, LOGPIXELSX)) : 96;
    if (screen != nullptr) {
        ReleaseDC(nullptr, screen);
    }
    return dpi == 0 ? 96 : dpi;
}

int Width(const RECT& rect) {
    return rect.right - rect.left;
}

int Height(const RECT& rect) {
    return rect.bottom - rect.top;
}

// 取某显示器的工作区（去掉任务栏后的可用区域）；取不到时回退到系统主工作区。
// 各处窗口定位/吸附/弹出位置的计算共用这一份，避免重复展开同一组调用。
RECT WorkAreaForMonitor(HMONITOR monitor) {
    MONITORINFO info{ sizeof(info) };
    if (monitor != nullptr && GetMonitorInfoW(monitor, &info)) {
        return info.rcWork;
    }
    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    return workArea;
}

// 在颜色各通道上加 amount（封顶 255），用于从皮肤底色派生略亮一档的背景。
COLORREF LiftColor(COLORREF color, int amount) {
    return RGB((std::min)(255, GetRValue(color) + amount),
        (std::min)(255, GetGValue(color) + amount),
        (std::min)(255, GetBValue(color) + amount));
}

bool IsExistingFile(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool IsExistingDirectory(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool CollectFolderFiles(const std::wstring& folder, std::vector<std::wstring>& files) {
    namespace fs = std::filesystem;
    std::error_code error;
    fs::recursive_directory_iterator iterator(fs::path(folder), fs::directory_options::skip_permission_denied, error);
    const fs::recursive_directory_iterator end;
    if (error) {
        return false;
    }

    while (iterator != end) {
        std::error_code typeError;
        if (iterator->is_regular_file(typeError) && !typeError && Playlist::IsSupported(iterator->path().wstring())) {
            files.push_back(iterator->path().wstring());
        }
        iterator.increment(error);
        if (error) {
            return false;
        }
    }
    return true;
}

HWND CreateOwnerButton(HWND parent, int id, const wchar_t* text, HFONT font, bool tabStop = true) {
    DWORD style = WS_CHILD | WS_VISIBLE | BS_OWNERDRAW;
    if (tabStop) {
        style |= WS_TABSTOP;
    }
    HWND button = CreateWindowExW(0, WC_BUTTONW, text, style, 0, 0, 0, 0, parent,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), AppInstance(), nullptr);
    if (button != nullptr) {
        SendMessageW(button, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }
    return button;
}

void MoveControl(HWND control, int x, int y, int width, int height) {
    if (control != nullptr) {
        MoveWindow(control, x, y, std::max(0, width), std::max(0, height), TRUE);
    }
}

constexpr wchar_t LyricsEditorPreviousProcProperty[] = L"LockKingLyricsEditorPreviousProc";
constexpr wchar_t LyricsEditorSelfProperty[] = L"LockKingLyricsEditorSelf";

BOOL CALLBACK ComboChildCursorEnum(HWND child, LPARAM) {
    ui::SubclassHandCursor(child);
    return TRUE;
}

void UseHandCursorForCombo(HWND combo) {
    ui::SubclassHandCursor(combo);
    EnumChildWindows(combo, ComboChildCursorEnum, 0);
}

// 所有弹窗统一使用播放器图标，避免标题栏显示系统默认图标。
void ApplyPlayerDialogIcon(HWND dialog) {
    const HICON icon = LoadIconW(AppInstance(), MAKEINTRESOURCEW(IDI_APP_ICON));
    SendMessageW(dialog, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
    SendMessageW(dialog, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
}

std::wstring TrimmedCopy(const std::wstring& value) {
    const auto notSpace = [](wchar_t character) {
        return std::iswspace(character) == 0;
    };
    const auto first = std::find_if(value.begin(), value.end(), notSpace);
    if (first == value.end()) {
        return {};
    }
    const auto last = std::find_if(value.rbegin(), value.rend(), notSpace).base();
    return std::wstring(first, last);
}

INT_PTR CALLBACK RenamePlaylistDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        ApplyPlayerDialogIcon(dialog);
        const auto* name = reinterpret_cast<const std::wstring*>(lParam);
        SetDlgItemTextW(dialog, IDC_PLAYLIST_NAME_EDIT, name->c_str());
        SendDlgItemMessageW(dialog, IDC_PLAYLIST_NAME_EDIT, EM_LIMITTEXT, 128, 0);
        ui::SubclassHandCursor(GetDlgItem(dialog, IDOK));
        ui::SubclassHandCursor(GetDlgItem(dialog, IDCANCEL));
        const HWND edit = GetDlgItem(dialog, IDC_PLAYLIST_NAME_EDIT);
        SendMessageW(edit, EM_SETSEL, 0, -1);
        SetFocus(edit);
        return FALSE;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK) {
            auto* name = reinterpret_cast<std::wstring*>(GetWindowLongPtrW(dialog, DWLP_USER));
            const int length = GetWindowTextLengthW(GetDlgItem(dialog, IDC_PLAYLIST_NAME_EDIT));
            std::vector<wchar_t> buffer(static_cast<std::size_t>(length) + 1, L'\0');
            GetDlgItemTextW(dialog, IDC_PLAYLIST_NAME_EDIT, buffer.data(),
                static_cast<int>(buffer.size()));
            *name = TrimmedCopy(buffer.data());
            if (name->empty()) {
                MessageBoxW(dialog, L"播放列表名称不能为空。", L"重命名播放列表",
                    MB_OK | MB_ICONWARNING);
                SetFocus(GetDlgItem(dialog, IDC_PLAYLIST_NAME_EDIT));
                return TRUE;
            }
            EndDialog(dialog, IDOK);
            return TRUE;
        }
        if (LOWORD(wParam) == IDCANCEL) {
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

INT_PTR CALLBACK AboutDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_INITDIALOG: {
        const HICON icon = LoadIconW(AppInstance(), MAKEINTRESOURCEW(IDI_APP_ICON));
        SendMessageW(dialog, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
        SendMessageW(dialog, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
        ui::SubclassHandCursor(GetDlgItem(dialog, IDC_ABOUT_WEBSITE));
        ui::SubclassHandCursor(GetDlgItem(dialog, IDC_ABOUT_EMAIL));
        ui::SubclassHandCursor(GetDlgItem(dialog, IDOK));
        SetFocus(GetDlgItem(dialog, IDOK));
        return FALSE;
    }
    case WM_CTLCOLORSTATIC: {
        const HWND control = reinterpret_cast<HWND>(lParam);
        if (control == GetDlgItem(dialog, IDC_ABOUT_WEBSITE) || control == GetDlgItem(dialog, IDC_ABOUT_EMAIL)) {
            const HDC dc = reinterpret_cast<HDC>(wParam);
            SetTextColor(dc, RGB(0, 102, 204));
            SetBkMode(dc, TRANSPARENT);
            return reinterpret_cast<INT_PTR>(GetSysColorBrush(COLOR_BTNFACE));
        }
        break;
    }
    case WM_COMMAND:
        if (HIWORD(wParam) == STN_CLICKED &&
            (LOWORD(wParam) == IDC_ABOUT_WEBSITE || LOWORD(wParam) == IDC_ABOUT_EMAIL)) {
            const wchar_t* target = LOWORD(wParam) == IDC_ABOUT_WEBSITE ?
                L"https://www.zsfks.top/player.php" : L"mailto:zsfks@qq.com";
            SetFocus(GetDlgItem(dialog, IDOK));
            ShellExecuteW(dialog, L"open", target, nullptr, nullptr, SW_SHOWNORMAL);
            return TRUE;
        }
        if (LOWORD(wParam) == IDOK || LOWORD(wParam) == IDCANCEL) {
            EndDialog(dialog, LOWORD(wParam));
            return TRUE;
        }
        break;
    case WM_CLOSE:
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

// ---------------- 格式转换对话框 ----------------

struct ConvertDialogContext {
    std::vector<std::wstring> inputFiles;
    ConvertFormat format = ConvertFormat::Mp3;
    int bitrateKbps = 320;
    std::wstring outputFolder;
    bool openFolderWhenDone = true;
    std::atomic<bool> cancel{false};
    std::atomic<bool> running{false};
    std::atomic<bool> finished{false};
    // 转换中用户要求关闭：等工作线程结束后再关闭对话框，避免 UI 线程阻塞 join。
    bool closeWhenDone = false;
    std::mutex mutex;
    int successCount = 0;
    int failCount = 0;
    int currentIndex = 0;
    std::wstring currentFile;
    std::wstring lastError;
    std::thread worker;
    HWND dialog = nullptr;
};

struct ConvertBitrateOption {
    const wchar_t* label;
    int kbps;
};

const ConvertBitrateOption kConvertBitrates[] = {
    { L"极高（320 kbps）", 320 },
    { L"很高（256 kbps）", 256 },
    { L"高（192 kbps）", 192 },
    { L"较高（128 kbps）", 128 },
    { L"标准（96 kbps）", 96 },
};

bool PickConvertFolder(HWND owner, std::wstring& folder) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IFileOpenDialog> dialog;
    const HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&dialog));
    if (FAILED(hr) || dialog == nullptr) {
        return false;
    }
    dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dialog->SetTitle(L"选择输出文件夹");
    if (!folder.empty()) {
        ComPtr<IShellItem> shellFolder;
        if (SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr,
                IID_PPV_ARGS(&shellFolder)))) {
            dialog->SetFolder(shellFolder.Get());
        }
    }
    if (FAILED(dialog->Show(owner))) {
        return false;
    }
    ComPtr<IShellItem> item;
    if (FAILED(dialog->GetResult(&item)) || item == nullptr) {
        return false;
    }
    PWSTR path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || path == nullptr) {
        return false;
    }
    folder = path;
    CoTaskMemFree(path);
    return true;
}

std::wstring BuildConvertOutputPath(const std::wstring& input,
                                    const std::wstring& folder,
                                    const std::wstring& ext) {
    namespace fs = std::filesystem;
    const fs::path inputPath(input);
    fs::path output = fs::path(folder) / (inputPath.stem().wstring() + L"." + ext);
    // 避免输出路径与源文件相同而覆盖源文件。
    std::error_code ec;
    if (output.lexically_normal() == inputPath.lexically_normal() ||
        (fs::exists(output, ec) && fs::exists(inputPath, ec) &&
         fs::equivalent(output, inputPath, ec))) {
        output = fs::path(folder) / (inputPath.stem().wstring() + L"_转换." + ext);
    }
    return output.wstring();
}

void ConvertWorker(ConvertDialogContext* ctx) {
    const HRESULT comInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool comInitialized = SUCCEEDED(comInit);

    int success = 0;
    int fail = 0;
    std::wstring lastError;
    const int total = static_cast<int>(ctx->inputFiles.size());
    int lastOverallPercent = -1;

    for (int i = 0; i < total; ++i) {
        if (ctx->cancel.load()) {
            break;
        }
        const std::wstring& input = ctx->inputFiles[static_cast<std::size_t>(i)];
        const std::wstring ext = ConvertExtension(ctx->format);
        const std::wstring output = BuildConvertOutputPath(input, ctx->outputFolder, ext);

        namespace fs = std::filesystem;
        const std::wstring display = fs::path(input).filename().wstring();
        {
            std::lock_guard<std::mutex> lock(ctx->mutex);
            ctx->currentIndex = i + 1;
            ctx->currentFile = display;
        }
        PostMessageW(ctx->dialog, WmAppConvertProgress, 0, 0);

        std::wstring error;
        const bool ok = ConvertAudioFile(input, output, ctx->format, ctx->bitrateKbps,
            ctx->cancel,
            [&](double fileProgress) {
                if (ctx->cancel.load()) {
                    return;
                }
                const double overall = (static_cast<double>(i) + fileProgress) /
                    static_cast<double>(total);
                const int percent = std::clamp(static_cast<int>(overall * 100.0), 0, 100);
                if (percent != lastOverallPercent) {
                    lastOverallPercent = percent;
                    PostMessageW(ctx->dialog, WmAppConvertProgress, percent, 0);
                }
            }, error);
        if (ok) {
            ++success;
        } else {
            ++fail;
            if (!error.empty() && error != L"已取消") {
                lastError = error;
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(ctx->mutex);
        ctx->successCount = success;
        ctx->failCount = fail;
        ctx->lastError = lastError;
    }
    ctx->running.store(false);
    PostMessageW(ctx->dialog, WmAppConvertDone, 0, 0);

    if (comInitialized) {
        CoUninitialize();
    }
}

// 转换中请求取消并关闭：只置标志、禁用按钮，由完成消息关闭对话框，
// 避免在 UI 线程 join 工作线程导致窗口“无响应”。
void RequestConvertCancel(HWND dialog, ConvertDialogContext* ctx) {
    ctx->cancel.store(true);
    ctx->closeWhenDone = true;
    SetDlgItemTextW(dialog, IDC_CONVERT_STATUS_TEXT, L"正在取消，请稍候...");
    EnableWindow(GetDlgItem(dialog, IDOK), FALSE);
    EnableWindow(GetDlgItem(dialog, IDCANCEL), FALSE);
}

INT_PTR CALLBACK ConvertDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* ctx = reinterpret_cast<ConvertDialogContext*>(GetWindowLongPtrW(dialog, DWLP_USER));
    switch (message) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<ConvertDialogContext*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        ctx->dialog = dialog;
        const HICON icon = LoadIconW(AppInstance(), MAKEINTRESOURCEW(IDI_APP_ICON));
        SendMessageW(dialog, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
        SendMessageW(dialog, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));

        const HWND list = GetDlgItem(dialog, IDC_CONVERT_FILE_LIST);
        namespace fs = std::filesystem;
        for (const auto& file : ctx->inputFiles) {
            const std::wstring display = fs::path(file).filename().wstring();
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(display.c_str()));
        }

        const HWND combo = GetDlgItem(dialog, IDC_CONVERT_FORMAT_COMBO);
        int selected = 0;
        int index = 0;
        for (const auto& info : ConvertFormatList()) {
            SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(info.displayName));
            if (info.format == ctx->format) {
                selected = index;
            }
            ++index;
        }
        SendMessageW(combo, CB_SETCURSEL, selected, 0);

        const HWND bitrateCombo = GetDlgItem(dialog, IDC_CONVERT_BITRATE_COMBO);
        for (const auto& option : kConvertBitrates) {
            SendMessageW(bitrateCombo, CB_ADDSTRING, 0,
                reinterpret_cast<LPARAM>(option.label));
        }
        int bitrateIndex = 0; // 默认最高质量
        for (int i = 0; i < static_cast<int>(_countof(kConvertBitrates)); ++i) {
            if (kConvertBitrates[i].kbps == ctx->bitrateKbps) {
                bitrateIndex = i;
            }
        }
        SendMessageW(bitrateCombo, CB_SETCURSEL, bitrateIndex, 0);
        EnableWindow(bitrateCombo, ctx->format != ConvertFormat::Wav);

        SetDlgItemTextW(dialog, IDC_CONVERT_FOLDER_EDIT, ctx->outputFolder.c_str());
        SendMessageW(GetDlgItem(dialog, IDC_CONVERT_OPEN_FOLDER_CHK), BM_SETCHECK, BST_CHECKED, 0);

        SendMessageW(GetDlgItem(dialog, IDC_CONVERT_PROGRESS), PBM_SETRANGE, 0, MAKELPARAM(0, 100));
        SendMessageW(GetDlgItem(dialog, IDC_CONVERT_PROGRESS), PBM_SETPOS, 0, 0);

        std::wstring status = L"就绪：共 " + std::to_wstring(ctx->inputFiles.size()) + L" 首待转换";
        SetDlgItemTextW(dialog, IDC_CONVERT_STATUS_TEXT, status.c_str());
        return FALSE;
    }
    case WM_MOVING:
        ui::SnapRectToPlayerWindows(dialog, reinterpret_cast<RECT*>(lParam));
        return TRUE;
    case WM_COMMAND: {
        const int id = LOWORD(wParam);
        if (id == IDC_CONVERT_BROWSE_BTN) {
            std::wstring folder;
            const int length = GetWindowTextLengthW(GetDlgItem(dialog, IDC_CONVERT_FOLDER_EDIT));
            std::vector<wchar_t> buffer(static_cast<std::size_t>(length) + 1, L'\0');
            GetDlgItemTextW(dialog, IDC_CONVERT_FOLDER_EDIT, buffer.data(),
                static_cast<int>(buffer.size()));
            folder = buffer.data();
            if (PickConvertFolder(dialog, folder)) {
                SetDlgItemTextW(dialog, IDC_CONVERT_FOLDER_EDIT, folder.c_str());
            }
            return TRUE;
        }
        if (id == IDC_CONVERT_FORMAT_COMBO && HIWORD(wParam) == CBN_SELCHANGE) {
            const int sel = static_cast<int>(SendMessageW(
                GetDlgItem(dialog, IDC_CONVERT_FORMAT_COMBO), CB_GETCURSEL, 0, 0));
            const auto& formats = ConvertFormatList();
            const bool lossless = sel >= 0 && sel < static_cast<int>(formats.size()) &&
                formats[static_cast<std::size_t>(sel)].format == ConvertFormat::Wav;
            EnableWindow(GetDlgItem(dialog, IDC_CONVERT_BITRATE_COMBO), !lossless);
            return TRUE;
        }
        if (id == IDOK) {
            if (ctx->finished.load()) {
                EndDialog(dialog, IDOK);
                return TRUE;
            }
            if (ctx->running.load()) {
                return TRUE;
            }
            const int length = GetWindowTextLengthW(GetDlgItem(dialog, IDC_CONVERT_FOLDER_EDIT));
            std::vector<wchar_t> buffer(static_cast<std::size_t>(length) + 1, L'\0');
            GetDlgItemTextW(dialog, IDC_CONVERT_FOLDER_EDIT, buffer.data(),
                static_cast<int>(buffer.size()));
            std::wstring folder = TrimmedCopy(buffer.data());
            if (folder.empty()) {
                MessageBoxW(dialog, L"请选择输出文件夹。", L"格式转换", MB_OK | MB_ICONWARNING);
                SetFocus(GetDlgItem(dialog, IDC_CONVERT_FOLDER_EDIT));
                return TRUE;
            }
            if (!CreateDirectoryW(folder.c_str(), nullptr) &&
                GetLastError() != ERROR_ALREADY_EXISTS) {
                MessageBoxW(dialog, L"无法创建输出文件夹，请检查路径是否正确。",
                    L"格式转换", MB_OK | MB_ICONWARNING);
                SetFocus(GetDlgItem(dialog, IDC_CONVERT_FOLDER_EDIT));
                return TRUE;
            }

            const int comboSel = static_cast<int>(SendMessageW(
                GetDlgItem(dialog, IDC_CONVERT_FORMAT_COMBO), CB_GETCURSEL, 0, 0));
            const auto& formats = ConvertFormatList();
            if (comboSel < 0 || comboSel >= static_cast<int>(formats.size())) {
                MessageBoxW(dialog, L"请选择输出格式。", L"格式转换", MB_OK | MB_ICONWARNING);
                return TRUE;
            }
            ctx->format = formats[static_cast<std::size_t>(comboSel)].format;
            const int bitrateSel = static_cast<int>(SendMessageW(
                GetDlgItem(dialog, IDC_CONVERT_BITRATE_COMBO), CB_GETCURSEL, 0, 0));
            if (bitrateSel >= 0 && bitrateSel < static_cast<int>(_countof(kConvertBitrates))) {
                ctx->bitrateKbps = kConvertBitrates[bitrateSel].kbps;
            }
            ctx->outputFolder = folder;
            ctx->openFolderWhenDone = SendMessageW(GetDlgItem(dialog, IDC_CONVERT_OPEN_FOLDER_CHK),
                BM_GETCHECK, 0, 0) == BST_CHECKED;

            ctx->cancel.store(false);
            ctx->running.store(true);
            EnableWindow(GetDlgItem(dialog, IDC_CONVERT_FORMAT_COMBO), FALSE);
            EnableWindow(GetDlgItem(dialog, IDC_CONVERT_BITRATE_COMBO), FALSE);
            EnableWindow(GetDlgItem(dialog, IDC_CONVERT_FOLDER_EDIT), FALSE);
            EnableWindow(GetDlgItem(dialog, IDC_CONVERT_BROWSE_BTN), FALSE);
            EnableWindow(GetDlgItem(dialog, IDC_CONVERT_OPEN_FOLDER_CHK), FALSE);
            EnableWindow(GetDlgItem(dialog, IDOK), FALSE);
            SetDlgItemTextW(dialog, IDC_CONVERT_STATUS_TEXT, L"正在转换，请稍候...");
            ctx->worker = std::thread(ConvertWorker, ctx);
            return TRUE;
        }
        if (id == IDCANCEL) {
            if (ctx->running.load()) {
                RequestConvertCancel(dialog, ctx);
                return TRUE;
            }
            ctx->cancel.store(true);
            if (ctx->worker.joinable()) {
                ctx->worker.join();
            }
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
        break;
    }
    case WmAppConvertProgress: {
        const int percent = static_cast<int>(wParam);
        if (percent >= 0) {
            SendMessageW(GetDlgItem(dialog, IDC_CONVERT_PROGRESS), PBM_SETPOS, percent, 0);
        }
        std::wstring current;
        int currentIndex = 0;
        int total = 0;
        {
            std::lock_guard<std::mutex> lock(ctx->mutex);
            current = ctx->currentFile;
            currentIndex = ctx->currentIndex;
            total = static_cast<int>(ctx->inputFiles.size());
        }
        std::wstring status = L"正在转换 " + std::to_wstring(currentIndex) + L"/" +
            std::to_wstring(total) + L"：" + current;
        if (percent > 0) {
            status += L"  " + std::to_wstring(percent) + L"%";
        }
        SetDlgItemTextW(dialog, IDC_CONVERT_STATUS_TEXT, status.c_str());
        return TRUE;
    }
    case WmAppConvertDone: {
        ctx->running.store(false);
        ctx->finished.store(true);
        if (ctx->worker.joinable()) {
            ctx->worker.join();
        }
        int success = 0;
        int fail = 0;
        std::wstring lastError;
        {
            std::lock_guard<std::mutex> lock(ctx->mutex);
            success = ctx->successCount;
            fail = ctx->failCount;
            lastError = ctx->lastError;
        }
        if (ctx->closeWhenDone) {
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
        SendMessageW(GetDlgItem(dialog, IDC_CONVERT_PROGRESS), PBM_SETPOS, 100, 0);
        std::wstring status = L"转换完成：成功 " + std::to_wstring(success) +
            L" 首，失败 " + std::to_wstring(fail) + L" 首";
        if (fail > 0 && !lastError.empty()) {
            status += L"（" + lastError + L"）";
        }
        SetDlgItemTextW(dialog, IDC_CONVERT_STATUS_TEXT, status.c_str());
        SetDlgItemTextW(dialog, IDOK, L"关闭");
        EnableWindow(GetDlgItem(dialog, IDOK), TRUE);
        EnableWindow(GetDlgItem(dialog, IDCANCEL), TRUE);
        if (ctx->openFolderWhenDone && success > 0 && !ctx->outputFolder.empty()) {
            ShellExecuteW(dialog, L"open", ctx->outputFolder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        return TRUE;
    }
    case WM_CLOSE: {
        if (ctx->running.load()) {
            RequestConvertCancel(dialog, ctx);
            return TRUE;
        }
        ctx->cancel.store(true);
        if (ctx->worker.joinable()) {
            ctx->worker.join();
        }
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    }
    return FALSE;
}

} // namespace

// 单个后台线程串行读取媒体元数据，避免切换列表时在 UI 线程逐个打开文件。
// 队列和结果只保存路径与值对象；曲目指针、播放列表和设置始终留在 UI 线程。
class MetadataWorker {
public:
    struct Result {
        std::wstring path;
        MediaMetadata metadata;
    };

    explicit MetadataWorker(HWND window)
        : window_(window), worker_(&MetadataWorker::Run, this) {
    }

    ~MetadataWorker() {
        Stop();
    }

    void RequestBatch(const std::vector<std::wstring>& paths) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) {
                return;
            }
            for (const std::wstring& path : paths) {
                if (pendingPaths_.find(path) == pendingPaths_.end()) {
                    pendingPaths_.insert(path);
                    requests_.push_back(path);
                }
            }
        }
        condition_.notify_one();
    }

    std::vector<Result> DrainResults() {
        std::vector<Result> drained;
        std::lock_guard<std::mutex> lock(mutex_);
        notificationPending_ = false;
        for (const Result& result : results_) {
            pendingPaths_.erase(result.path);
        }
        drained.swap(results_);
        return drained;
    }

    void Stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            requests_.clear();
        }
        condition_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
    }

private:
    void Run() {
        const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        for (;;) {
            std::wstring path;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                condition_.wait(lock, [this] { return stopping_ || !requests_.empty(); });
                if (stopping_) {
                    break;
                }
                path = std::move(requests_.front());
                requests_.pop_front();
            }

            MediaMetadata metadata = MediaEnginePlayer::QueryMetadata(path);
            bool notify = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (stopping_) {
                    break;
                }
                results_.push_back(Result{ std::move(path), std::move(metadata) });
                // 当前批次读取完成后统一通知，避免首次打开列表时逐首重绘造成抖动。
                if (!notificationPending_ && requests_.empty()) {
                    notificationPending_ = true;
                    notify = true;
                }
            }
            if (notify && !PostMessageW(window_, WmAppMetadataReady, 0, 0)) {
                std::lock_guard<std::mutex> lock(mutex_);
                notificationPending_ = false;
            }
        }
        if (SUCCEEDED(comResult)) {
            CoUninitialize();
        }
    }

    HWND window_ = nullptr;
    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<std::wstring> requests_;
    std::vector<Result> results_;
    std::unordered_set<std::wstring> pendingPaths_;
    bool notificationPending_ = false;
    bool stopping_ = false;
};

// 启动后后台读取官网版本号；只回传“确有更高版本”的结果，不下载任何文件。
class UpdateChecker {
public:
    struct Result {
        std::wstring current;
        std::wstring latest;
    };

    explicit UpdateChecker(HWND window)
        : window_(window), worker_(&UpdateChecker::Run, this) {
    }

    ~UpdateChecker() {
        Stop();
    }

    Result GetResult() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return result_;
    }

    void Stop() {
        stopping_.store(true, std::memory_order_release);
        if (worker_.joinable()) {
            worker_.join();
        }
    }

private:
    using Version = std::array<int, 4>;

    struct HttpHandle {
        HINTERNET handle = nullptr;
        ~HttpHandle() {
            if (handle != nullptr) {
                WinHttpCloseHandle(handle);
            }
        }
    };

    static bool ReadCurrentVersion(Version& version) {
        wchar_t fileName[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, fileName, static_cast<DWORD>(std::size(fileName))) == 0) {
            return false;
        }
        DWORD ignored = 0;
        const DWORD size = GetFileVersionInfoSizeW(fileName, &ignored);
        if (size == 0) {
            return false;
        }
        std::vector<unsigned char> data(size);
        if (!GetFileVersionInfoW(fileName, 0, size, data.data())) {
            return false;
        }
        VS_FIXEDFILEINFO* fixedInfo = nullptr;
        UINT fixedSize = 0;
        if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<LPVOID*>(&fixedInfo), &fixedSize) ||
            fixedInfo == nullptr || fixedSize < sizeof(VS_FIXEDFILEINFO) ||
            fixedInfo->dwSignature != 0xFEEF04BD) {
            return false;
        }
        version = Version{
            static_cast<int>(HIWORD(fixedInfo->dwFileVersionMS)),
            static_cast<int>(LOWORD(fixedInfo->dwFileVersionMS)),
            static_cast<int>(HIWORD(fixedInfo->dwFileVersionLS)),
            static_cast<int>(LOWORD(fixedInfo->dwFileVersionLS))
        };
        return true;
    }

    static std::wstring VersionText(const Version& version) {
        return std::to_wstring(version[0]) + L"." + std::to_wstring(version[1]) + L"." +
            std::to_wstring(version[2]) + L"." + std::to_wstring(version[3]);
    }

    static bool ParseVersion(const std::string& text, Version& version) {
        const auto space = [](char c) {
            return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
        };
        std::size_t first = 0;
        std::size_t last = text.size();
        while (first < last && space(text[first])) {
            ++first;
        }
        while (last > first && space(text[last - 1])) {
            --last;
        }
        std::size_t position = first;
        for (int index = 0; index < 4; ++index) {
            int value = 0;
            int digits = 0;
            while (position < last && text[position] >= '0' && text[position] <= '9') {
                if (++digits > 5) {
                    return false;
                }
                value = value * 10 + (text[position] - '0');
                ++position;
            }
            if (digits == 0 || value > 65535) {
                return false;
            }
            version[static_cast<std::size_t>(index)] = value;
            if (index < 3) {
                if (position >= last || text[position] != '.') {
                    return false;
                }
                ++position;
            }
        }
        return position == last;
    }

    static bool FetchRemoteVersion(Version& latest) {
        constexpr wchar_t UpdateUrl[] = L"https://www.zsfks.top/downloads/player-version.txt";
        URL_COMPONENTS parts{ sizeof(parts) };
        wchar_t host[256]{};
        wchar_t path[2048]{};
        wchar_t extra[512]{};
        parts.lpszHostName = host;
        parts.dwHostNameLength = static_cast<DWORD>(std::size(host));
        parts.lpszUrlPath = path;
        parts.dwUrlPathLength = static_cast<DWORD>(std::size(path));
        parts.lpszExtraInfo = extra;
        parts.dwExtraInfoLength = static_cast<DWORD>(std::size(extra));
        if (!WinHttpCrackUrl(UpdateUrl, 0, 0, &parts) ||
            (parts.nScheme != INTERNET_SCHEME_HTTPS && parts.nScheme != INTERNET_SCHEME_HTTP)) {
            return false;
        }

        HttpHandle session;
        session.handle = WinHttpOpen(L"LockKingPlayer/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (session.handle == nullptr ||
            !WinHttpSetTimeouts(session.handle, 1500, 1500, 1500, 1500)) {
            return false;
        }
        // 优先使用 TLS 1.2；旧系统不支持该选项时保留系统默认安全协议。
        DWORD secureProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(session.handle, WINHTTP_OPTION_SECURE_PROTOCOLS,
            &secureProtocols, sizeof(secureProtocols));

        HttpHandle connection;
        connection.handle = WinHttpConnect(session.handle, host, parts.nPort, 0);
        if (connection.handle == nullptr) {
            return false;
        }
        std::wstring target = parts.lpszUrlPath != nullptr ? parts.lpszUrlPath : L"/";
        if (parts.lpszExtraInfo != nullptr) {
            target += parts.lpszExtraInfo;
        }
        target += target.find(L'?') == std::wstring::npos ? L"?t=" : L"&t=";
        target += std::to_wstring(GetTickCount64());
        const DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
        HttpHandle request;
        request.handle = WinHttpOpenRequest(connection.handle, L"GET", target.c_str(), nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (request.handle == nullptr) {
            return false;
        }
        WinHttpAddRequestHeaders(request.handle, L"Cache-Control: no-cache\r\nPragma: no-cache",
            static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);
        if (!WinHttpSendRequest(request.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(request.handle, nullptr)) {
            return false;
        }
        DWORD status = 0;
        DWORD statusSize = sizeof(status);
        if (!WinHttpQueryHeaders(request.handle,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX) ||
            status != 200) {
            return false;
        }

        std::string body;
        for (;;) {
            DWORD available = 0;
            if (!WinHttpQueryDataAvailable(request.handle, &available)) {
                return false;
            }
            if (available == 0) {
                break;
            }
            if (available > 4096 || body.size() + available > 4096) {
                return false;
            }
            std::string chunk(available, '\0');
            DWORD read = 0;
            if (!WinHttpReadData(request.handle, chunk.data(), available, &read)) {
                return false;
            }
            if (read == 0) {
                break;
            }
            body.append(chunk.data(), read);
        }
        return ParseVersion(body, latest);
    }

    void Run() {
        Version current{};
        Version latest{};
        if (!ReadCurrentVersion(current) || !FetchRemoteVersion(latest) ||
            !(latest > current) || stopping_.load(std::memory_order_acquire)) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            result_ = Result{ VersionText(current), VersionText(latest) };
        }
        if (!stopping_.load(std::memory_order_acquire)) {
            PostMessageW(window_, WmAppUpdateAvailable, 0, 0);
        }
    }

    HWND window_ = nullptr;
    std::thread worker_;
    std::atomic<bool> stopping_{ false };
    mutable std::mutex mutex_;
    Result result_;
};

// 与播放器一致的深色升级提示；确认结果只由调用方用于打开下载页。
class UpdatePromptWindow {
public:
    static bool ShowModal(HWND owner, const UpdateChecker::Result& versions) {
        UpdatePromptWindow prompt(owner, versions);
        return prompt.Run();
    }

private:
    UpdatePromptWindow(HWND owner, const UpdateChecker::Result& versions)
        : owner_(owner), versions_(versions), previousActive_(GetActiveWindow()), previousFocus_(GetFocus()) {
    }

    ~UpdatePromptWindow() {
        DeleteFonts();
    }

    static const wchar_t* ClassName() {
        return L"LockKingUpdatePromptWindow";
    }

    int S(int value) const {
        return ui::Scale(value, dpi_);
    }

    static LRESULT CALLBACK ButtonProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        const auto previous = reinterpret_cast<WNDPROC>(GetPropW(hwnd, UpdateButtonPreviousProperty));
        if (message == WM_MOUSEMOVE) {
            if (GetPropW(hwnd, UpdateButtonHoverProperty) == nullptr) {
                SetPropW(hwnd, UpdateButtonHoverProperty, reinterpret_cast<HANDLE>(static_cast<INT_PTR>(1)));
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            TRACKMOUSEEVENT tracking{ sizeof(tracking), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tracking);
        } else if (message == WM_MOUSELEAVE || message == WM_CAPTURECHANGED) {
            RemovePropW(hwnd, UpdateButtonHoverProperty);
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (message == WM_SETCURSOR && IsWindowEnabled(hwnd)) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        }
        if (message == WM_NCDESTROY) {
            RemovePropW(hwnd, UpdateButtonHoverProperty);
            RemovePropW(hwnd, UpdateButtonPreviousProperty);
            if (previous != nullptr) {
                SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(previous));
            }
        }
        return previous != nullptr ? CallWindowProcW(previous, hwnd, message, wParam, lParam)
            : DefWindowProcW(hwnd, message, wParam, lParam);
    }

    static void SubclassButton(HWND button) {
        const LONG_PTR previous = GetWindowLongPtrW(button, GWLP_WNDPROC);
        SetPropW(button, UpdateButtonPreviousProperty, reinterpret_cast<HANDLE>(previous));
        SetWindowLongPtrW(button, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&ButtonProc));
    }

    static void RoundWindow(HWND window, int radius) {
        RECT rect{};
        GetClientRect(window, &rect);
        HRGN region = CreateRoundRectRgn(rect.left, rect.top, rect.right + 1, rect.bottom + 1, radius, radius);
        if (region != nullptr && !SetWindowRgn(window, region, TRUE)) {
            DeleteObject(region);
        }
    }

    void DeleteFonts() {
        HFONT* fonts[] = { &titleFont_, &normalFont_, &versionFont_, &buttonFont_, &smallFont_ };
        for (HFONT* font : fonts) {
            if (*font != nullptr) {
                DeleteObject(*font);
                *font = nullptr;
            }
        }
    }

    void CreateFonts() {
        DeleteFonts();
        titleFont_ = ui::CreateUiFont(dpi_, 16, FW_BOLD);
        normalFont_ = ui::CreateUiFont(dpi_, 9, FW_NORMAL);
        versionFont_ = ui::CreateUiFont(dpi_, 10, FW_SEMIBOLD);
        buttonFont_ = ui::CreateUiFont(dpi_, 9, FW_SEMIBOLD);
        smallFont_ = ui::CreateUiFont(dpi_, 8, FW_NORMAL);
        const HWND buttons[] = { downloadButton_, laterButton_, closeButton_ };
        for (HWND button : buttons) {
            if (button != nullptr) {
                SendMessageW(button, WM_SETFONT, reinterpret_cast<WPARAM>(buttonFont_), TRUE);
            }
        }
    }

    void Layout() {
        if (hwnd_ == nullptr) {
            return;
        }
        RECT client{};
        GetClientRect(hwnd_, &client);
        const int margin = S(16);
        const int gap = S(10);
        const int buttonY = S(150);
        const int buttonWidth = (client.right - margin * 2 - gap) / 2;
        MoveControl(downloadButton_, margin, buttonY, buttonWidth, S(30));
        MoveControl(laterButton_, margin + buttonWidth + gap, buttonY, buttonWidth, S(30));
        MoveControl(closeButton_, client.right - S(34), S(10), S(20), S(20));
        RoundWindow(hwnd_, S(28));
        RoundWindow(downloadButton_, S(14));
        RoundWindow(laterButton_, S(14));
        RoundWindow(closeButton_, S(12));
    }

    bool OnCreate() {
        dpi_ = GetSystemDpiSafe();
        CreateFonts();
        downloadButton_ = CreateOwnerButton(hwnd_, IdcUpdateDownload, L"前往下载", buttonFont_);
        laterButton_ = CreateOwnerButton(hwnd_, IdcUpdateLater, L"稍后再说", buttonFont_);
        closeButton_ = CreateOwnerButton(hwnd_, IdcUpdateClose, L"×", buttonFont_, false);
        if (downloadButton_ == nullptr || laterButton_ == nullptr || closeButton_ == nullptr) {
            return false;
        }
        SubclassButton(downloadButton_);
        SubclassButton(laterButton_);
        SubclassButton(closeButton_);
        ApplyPlayerDialogIcon(hwnd_);
        Layout();
        return true;
    }

    void DrawButton(const DRAWITEMSTRUCT& item) const {
        const RECT rect = item.rcItem;
        const bool hovered = GetPropW(item.hwndItem, UpdateButtonHoverProperty) != nullptr;
        const bool pressed = (item.itemState & ODS_SELECTED) != 0;
        const bool focused = (item.itemState & ODS_FOCUS) != 0;
        const bool primary = item.CtlID == IdcUpdateDownload;
        const bool close = item.CtlID == IdcUpdateClose;
        COLORREF start = primary ? RGB(26, 95, 208) : RGB(20, 49, 70);
        COLORREF end = primary ? RGB(47, 170, 234) : start;
        if (close) {
            start = end = hovered ? RGB(174, 61, 76) : RGB(12, 33, 50);
        } else if (pressed) {
            start = primary ? RGB(19, 72, 159) : RGB(13, 35, 53);
            end = primary ? RGB(31, 126, 185) : start;
        } else if (hovered) {
            start = primary ? RGB(43, 119, 231) : RGB(29, 66, 91);
            end = primary ? RGB(65, 190, 245) : start;
        }
        if (primary) {
            ui::FillGradient(item.hDC, rect, start, end, false);
        } else {
            const HBRUSH brush = CreateSolidBrush(start);
            FillRect(item.hDC, &rect, brush);
            DeleteObject(brush);
        }
        const HPEN border = CreatePen(PS_SOLID, S(1),
            primary ? RGB(94, 194, 245) : (close ? RGB(70, 91, 107) : RGB(65, 101, 128)));
        const HGDIOBJ oldPen = SelectObject(item.hDC, border);
        const HGDIOBJ oldBrush = SelectObject(item.hDC, GetStockObject(NULL_BRUSH));
        RoundRect(item.hDC, rect.left, rect.top, rect.right, rect.bottom, S(close ? 12 : 14), S(close ? 12 : 14));
        SelectObject(item.hDC, oldBrush);
        SelectObject(item.hDC, oldPen);
        DeleteObject(border);

        wchar_t text[64]{};
        GetWindowTextW(item.hwndItem, text, static_cast<int>(std::size(text)));
        const HFONT font = reinterpret_cast<HFONT>(SendMessageW(item.hwndItem, WM_GETFONT, 0, 0));
        ui::DrawText(item.hDC, text, font != nullptr ? font : buttonFont_, rect,
            close ? RGB(198, 216, 229) : RGB(245, 251, 255),
            DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        if (focused) {
            RECT focusRect = rect;
            InflateRect(&focusRect, -S(4), -S(4));
            const HPEN focusPen = CreatePen(PS_SOLID, S(1), RGB(176, 226, 255));
            const HGDIOBJ oldFocusPen = SelectObject(item.hDC, focusPen);
            const HGDIOBJ oldFocusBrush = SelectObject(item.hDC, GetStockObject(NULL_BRUSH));
            RoundRect(item.hDC, focusRect.left, focusRect.top, focusRect.right, focusRect.bottom,
                S(close ? 10 : 12), S(close ? 10 : 12));
            SelectObject(item.hDC, oldFocusBrush);
            SelectObject(item.hDC, oldFocusPen);
            DeleteObject(focusPen);
        }
    }

    void Paint() {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(hwnd_, &paint);
        RECT client{};
        GetClientRect(hwnd_, &client);
        const int width = client.right - client.left;
        const int height = client.bottom - client.top;
        const HDC buffer = CreateCompatibleDC(dc);
        const HBITMAP bitmap = CreateCompatibleBitmap(dc, width, height);
        const HGDIOBJ oldBitmap = SelectObject(buffer, bitmap);
        ui::FillGradient(buffer, client, RGB(8, 23, 39), RGB(15, 48, 72), true);

        RECT accent{ S(16), S(55), S(42), S(57) };
        ui::FillGradient(buffer, accent, RGB(47, 170, 234), RGB(112, 103, 240), false);
        ui::DrawText(buffer, L"版本更新", smallFont_, RECT{ S(16), S(10), S(160), S(26) },
            RGB(93, 194, 240));
        ui::DrawText(buffer, L"发现新版本", titleFont_, RECT{ S(16), S(27), S(230), S(52) },
            RGB(241, 249, 255));

        RECT card{ S(16), S(62), width - S(16), S(114) };
        const HBRUSH cardBrush = CreateSolidBrush(RGB(16, 42, 62));
        const HPEN cardPen = CreatePen(PS_SOLID, S(1), RGB(52, 88, 113));
        const HGDIOBJ oldBrush = SelectObject(buffer, cardBrush);
        const HGDIOBJ oldPen = SelectObject(buffer, cardPen);
        RoundRect(buffer, card.left, card.top, card.right, card.bottom, S(16), S(16));
        SelectObject(buffer, oldPen);
        SelectObject(buffer, oldBrush);
        DeleteObject(cardPen);
        DeleteObject(cardBrush);

        ui::DrawText(buffer, L"当前版本", normalFont_,
            RECT{ S(28), S(68), S(110), S(86) }, RGB(157, 181, 199));
        ui::DrawText(buffer, versions_.current, versionFont_,
            RECT{ width - S(130), S(68), width - S(28), S(86) }, RGB(218, 231, 240),
            DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
        ui::DrawText(buffer, L"最新版本", normalFont_,
            RECT{ S(28), S(90), S(110), S(110) }, RGB(157, 181, 199));
        ui::DrawText(buffer, versions_.latest, versionFont_,
            RECT{ width - S(130), S(90), width - S(28), S(110) }, RGB(83, 211, 250),
            DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
        ui::DrawText(buffer, L"仅打开官网，不自动下载安装。", normalFont_,
            RECT{ S(16), S(122), width - S(16), S(142) }, RGB(157, 181, 199),
            DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

        const HPEN border = CreatePen(PS_SOLID, S(1), RGB(52, 88, 113));
        const HGDIOBJ borderPen = SelectObject(buffer, border);
        const HGDIOBJ borderBrush = SelectObject(buffer, GetStockObject(NULL_BRUSH));
        RoundRect(buffer, 0, 0, width, height, S(28), S(28));
        SelectObject(buffer, borderBrush);
        SelectObject(buffer, borderPen);
        DeleteObject(border);

        BitBlt(dc, 0, 0, width, height, buffer, 0, 0, SRCCOPY);
        SelectObject(buffer, oldBitmap);
        DeleteObject(bitmap);
        DeleteDC(buffer);
        EndPaint(hwnd_, &paint);
    }

    void Finish(bool accepted) {
        accepted_ = accepted;
        if (hwnd_ != nullptr) {
            DestroyWindow(hwnd_);
        }
    }

    void RestoreOwner() {
        if (disableOwner_ && IsWindow(owner_)) {
            EnableWindow(owner_, TRUE);
        }
        disableOwner_ = false;
        if (IsWindow(previousActive_)) {
            SetForegroundWindow(previousActive_);
            SetActiveWindow(previousActive_);
        } else if (IsWindow(owner_) && IsWindowEnabled(owner_)) {
            SetForegroundWindow(owner_);
            SetActiveWindow(owner_);
        }
        if (IsWindow(previousFocus_) && IsWindowEnabled(previousFocus_)) {
            SetFocus(previousFocus_);
        }
    }

    bool Run() {
        WNDCLASSEXW windowClass{ sizeof(windowClass) };
        windowClass.hInstance = AppInstance();
        windowClass.lpfnWndProc = &WindowProc;
        windowClass.lpszClassName = ClassName();
        windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        if (RegisterClassExW(&windowClass) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return false;
        }
        dpi_ = GetSystemDpiSafe();
        const int width = S(280);
        const int height = S(192);
        RECT ownerRect{};
        GetWindowRect(owner_, &ownerRect);
        RECT workArea{ 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
        const HMONITOR monitor = MonitorFromWindow(owner_, MONITOR_DEFAULTTONEAREST);
        MONITORINFO monitorInfo{ sizeof(monitorInfo) };
        if (monitor != nullptr && GetMonitorInfoW(monitor, &monitorInfo)) {
            workArea = monitorInfo.rcWork;
        }
        int x = ownerRect.left + ((ownerRect.right - ownerRect.left) - width) / 2;
        int y = ownerRect.top + ((ownerRect.bottom - ownerRect.top) - height) / 2 + S(50);
        x = std::max<int>(workArea.left, std::min<int>(x, workArea.right - width));
        y = std::max<int>(workArea.top, std::min<int>(y, workArea.bottom - height));

        disableOwner_ = IsWindowEnabled(owner_) != FALSE;
        if (disableOwner_) {
            EnableWindow(owner_, FALSE);
        }
        CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_CONTROLPARENT | WS_EX_TOPMOST, ClassName(), AppTitle,
            WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, x, y, width, height, owner_, nullptr,
            AppInstance(), this);
        if (hwnd_ == nullptr) {
            RestoreOwner();
            return false;
        }
        ShowWindow(hwnd_, SW_SHOW);
        UpdateWindow(hwnd_);
        SetForegroundWindow(hwnd_);
        SetActiveWindow(hwnd_);
        SetFocus(downloadButton_);

        MSG message{};
        while (hwnd_ != nullptr) {
            const BOOL result = GetMessageW(&message, nullptr, 0, 0);
            if (result <= 0) {
                if (result == 0) {
                    PostQuitMessage(static_cast<int>(message.wParam));
                }
                break;
            }
            if (message.message == WM_KEYDOWN && message.wParam == VK_SHIFT) {
                shiftDown_ = true;
                continue;
            }
            if (message.message == WM_KEYUP && message.wParam == VK_SHIFT) {
                shiftDown_ = false;
                continue;
            }
            if (message.message == WM_KEYDOWN && message.wParam == VK_TAB) {
                const bool backward = shiftDown_ || (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                const HWND focus = GetFocus();
                const HWND next = backward
                    ? (focus == laterButton_ ? downloadButton_ : laterButton_)
                    : (focus == downloadButton_ ? laterButton_ : downloadButton_);
                SetFocus(next);
                continue;
            }
            if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) {
                Finish(false);
                continue;
            }
            if (message.message == WM_KEYDOWN && message.wParam == VK_RETURN) {
                const int focusId = GetDlgCtrlID(GetFocus());
                Finish(focusId == IdcUpdateDownload ||
                    (focusId != IdcUpdateLater && focusId != IdcUpdateClose));
                continue;
            }
            if (!IsDialogMessageW(hwnd_, &message)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        if (hwnd_ != nullptr) {
            DestroyWindow(hwnd_);
        }
        RestoreOwner();
        return accepted_;
    }

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == WM_CREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            auto* self = static_cast<UpdatePromptWindow*>(create->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            return self->OnCreate() ? 0 : -1;
        }
        auto* self = reinterpret_cast<UpdatePromptWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self == nullptr) {
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
        switch (message) {
        case WM_ERASEBKGND:
            return 1;
        case WM_NCHITTEST:
            // 子按钮仍自行处理鼠标消息，其余空白区域均可作为拖动标题栏。
            return HTCAPTION;
        case WM_PAINT:
            self->Paint();
            return 0;
        case WM_SIZE:
            self->Layout();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_DRAWITEM:
            self->DrawButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lParam));
            return TRUE;
        case WM_COMMAND:
            if (HIWORD(wParam) == BN_CLICKED) {
                const int id = LOWORD(wParam);
                if (id == IdcUpdateDownload || id == IdcUpdateLater || id == IdcUpdateClose) {
                    self->Finish(id == IdcUpdateDownload);
                    return 0;
                }
            }
            break;
        case WM_CLOSE:
            self->Finish(false);
            return 0;
        case WM_DPICHANGED:
            self->dpi_ = HIWORD(wParam);
            self->CreateFonts();
            if (lParam != 0) {
                const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
                SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                    suggested->right - suggested->left, suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
            }
            self->Layout();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_DESTROY:
            self->DeleteFonts();
            return 0;
        case WM_NCDESTROY:
            self->hwnd_ = nullptr;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
        default:
            break;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    HWND owner_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND previousActive_ = nullptr;
    HWND previousFocus_ = nullptr;
    HWND downloadButton_ = nullptr;
    HWND laterButton_ = nullptr;
    HWND closeButton_ = nullptr;
    UpdateChecker::Result versions_;
    UINT dpi_ = 96;
    HFONT titleFont_ = nullptr;
    HFONT normalFont_ = nullptr;
    HFONT versionFont_ = nullptr;
    HFONT buttonFont_ = nullptr;
    HFONT smallFont_ = nullptr;
    bool accepted_ = false;
    bool disableOwner_ = false;
    bool shiftDown_ = false;
};

MainWindow::MainWindow()
    : settingsStore_(), settings_(settingsStore_.Load()) {
    // 首次安装：没有任何已保存的窗口位置或面板布局信息。
    firstRun_ = !settings_.windowX.has_value() && !settings_.windowY.has_value() &&
        !settings_.lyricsWindow.has_value() && !settings_.playlistWindow.has_value() &&
        !settings_.equalizerWindow.has_value();
}

MainWindow::~MainWindow() {
    updateChecker_.reset();
    onlineLyricsWorker_.reset();
    metadataWorker_.reset();
    ReleaseVisualBuffer();
    if (audio_) {
        audio_->Shutdown();
        audio_.reset();
    }
    DeleteFonts();
}

bool MainWindow::Create(HINSTANCE instance) {
    instance_ = instance;
    dpi_ = GetSystemDpiSafe();
    ApplySkin(settings_.skinName);
    icon_ = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP_ICON));

    WNDCLASSEXW windowClass{ sizeof(windowClass) };
    windowClass.style = CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW;
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance;
    windowClass.hIcon = icon_;
    windowClass.hIconSm = icon_;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.lpszClassName = WindowClass;
    if (RegisterClassExW(&windowClass) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    WNDCLASSEXW panelClass{ sizeof(panelClass) };
    panelClass.style = CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW;
    panelClass.lpfnWndProc = PanelProc;
    panelClass.hInstance = instance;
    panelClass.hIcon = icon_;
    panelClass.hIconSm = icon_;
    panelClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    panelClass.lpszClassName = PanelWindowClass;
    if (RegisterClassExW(&panelClass) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    int logicalWidth = 0;
    int logicalHeight = 0;
    SkinWindowSize(logicalWidth, logicalHeight);
    const int width = ui::Scale(logicalWidth, dpi_);
    const int height = ui::Scale(logicalHeight, dpi_);

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    int x = workArea.left + (Width(workArea) - width) / 2;
    int y = workArea.top + (Height(workArea) - height) / 2;

    if (settings_.windowX && settings_.windowY) {
        RECT saved{ *settings_.windowX, *settings_.windowY,
            *settings_.windowX + width, *settings_.windowY + height };
        HMONITOR monitor = MonitorFromRect(&saved, MONITOR_DEFAULTTONULL);
        MONITORINFO monitorInfo{ sizeof(monitorInfo) };
        RECT intersection{};
        if (monitor != nullptr && GetMonitorInfoW(monitor, &monitorInfo) &&
            IntersectRect(&intersection, &saved, &monitorInfo.rcWork)) {
            x = saved.left;
            y = saved.top;
        }
    }

    const DWORD extendedStyle = WS_EX_APPWINDOW | (settings_.alwaysOnTop ? WS_EX_TOPMOST : 0);
    const DWORD style = WS_POPUP | WS_MINIMIZEBOX | WS_MAXIMIZEBOX |
        WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    return CreateWindowExW(extendedStyle, WindowClass, AppTitle, style, x, y, width, height,
        nullptr, nullptr, instance, this) != nullptr;
}

bool MainWindow::PreTranslateMessage(MSG& message) {
    if (hwnd_ == nullptr || closing_) {
        return false;
    }

    // 播放列表搜索浮层：Esc 清空并收起（焦点可能在组合框的内部编辑框上）。
    if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE &&
        playlistSearchActive_ && searchDialog_ != nullptr && IsWindow(searchDialog_) &&
        (GetFocus() == searchDialog_ || IsChild(searchDialog_, GetFocus()))) {
        TogglePlaylistSearch();
        return true;
    }

    // 播放列表：Ctrl+A 全选（焦点在列表、播放列表面板或主窗口时均生效）。
    if (message.message == WM_KEYDOWN && message.wParam == 'A' &&
        (GetKeyState(VK_CONTROL) & 0x8000) != 0 && playlistBox_ != nullptr) {
        const HWND focus = GetFocus();
        const bool inPlaylist = message.hwnd == playlistBox_ || focus == playlistBox_ ||
            (playlistWindow_ != nullptr &&
                (message.hwnd == playlistWindow_ || focus == playlistWindow_));
        if (inPlaylist || focus == hwnd_) {
            SelectAllPlaylist();
            return true;
        }
    }

    // 全屏歌词：Esc 退出（在此统一拦截，不依赖全屏窗口是否获得焦点）。
    if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE &&
        fullscreenLyrics_ != nullptr && fullscreenLyrics_->IsVisible()) {
        settings_.lyricsFullscreen = false;
        ApplyFullscreen();
        SaveSettingsNow();
        if (settingsDialog_ != nullptr && IsWindow(settingsDialog_)) {
            CheckDlgButton(settingsDialog_, IDC_LRC_FULLSCREEN, BST_UNCHECKED);
        }
        return true;
    }

    if (message.message == WM_SETCURSOR && LOWORD(message.lParam) == HTCLIENT &&
        SetHandCursorForClickableArea(message.hwnd)) {
        return true;
    }
    if (message.message == WM_MOUSEMOVE) {
        SetHandCursorForClickableArea(message.hwnd);
    }

    if (message.message == WM_LBUTTONUP && message.hwnd != nullptr) {
        const HWND parent = GetParent(message.hwnd);
        const bool combo = message.hwnd == modeCombo_ || message.hwnd == equalizerPresetCombo_;
        // 歌词编辑框内的点击不能被焦点清理逻辑抢走焦点，否则无法输入文字。
        const bool editorClick = lyricsEditor_ != nullptr &&
            (message.hwnd == lyricsEditor_ || IsChild(lyricsEditor_, message.hwnd));
        if (!combo && !editorClick && (parent == hwnd_ || parent == lyricsWindow_ ||
            parent == playlistWindow_ || parent == equalizerWindow_)) {
            PostMessageW(hwnd_, WmAppClearFocus, 0, reinterpret_cast<LPARAM>(parent));
        }
    }

    if (message.message == WM_MOUSEMOVE && message.hwnd == playlistBox_) {
        if (!playlistMouseTracking_) {
            TRACKMOUSEEVENT tracking{ sizeof(tracking), TME_LEAVE, playlistBox_, 0 };
            playlistMouseTracking_ = TrackMouseEvent(&tracking) != FALSE;
        }
        const LRESULT hit = SendMessageW(playlistBox_, LB_ITEMFROMPOINT, 0, message.lParam);
        int item = HIWORD(hit) == 0 ? static_cast<int>(LOWORD(hit)) : -1;
        if (item >= static_cast<int>(SendMessageW(playlistBox_, LB_GETCOUNT, 0, 0))) {
            item = -1;
        }
        if (item != hoveredPlaylistItem_) {
            hoveredPlaylistItem_ = item;
            UpdatePlaylistTooltip(item);
        }
    }
    if (message.message == WM_MOUSELEAVE && message.hwnd == playlistBox_) {
        playlistMouseTracking_ = false;
        hoveredPlaylistItem_ = -1;
        UpdatePlaylistTooltip(-1);
    }

    // 播放列表拖拽排序：按下时记录候选曲目，移动超过阈值后进入拖拽，松开时插入到目标位置。
    if (message.hwnd == playlistBox_) {
        if (message.message == WM_LBUTTONDOWN) {
            const LRESULT hit = SendMessageW(playlistBox_, LB_ITEMFROMPOINT, 0, message.lParam);
            if (HIWORD(hit) == 0) {
                const int item = static_cast<int>(LOWORD(hit));
                const LRESULT data = SendMessageW(playlistBox_, LB_GETITEMDATA, item, 0);
                playlistDragPending_ = true;
                playlistDragActive_ = false;
                playlistDragHoverIndex_ = -1;
                playlistDragIds_ = SelectedIds();
                if (data != LB_ERR && std::find(playlistDragIds_.begin(), playlistDragIds_.end(),
                    static_cast<std::uint64_t>(data)) == playlistDragIds_.end()) {
                    playlistDragIds_.assign(1, static_cast<std::uint64_t>(data));
                }
                GetCursorPos(&playlistDragOrigin_);
            }
        } else if (message.message == WM_MOUSEMOVE && playlistDragPending_) {
            POINT cursor{};
            GetCursorPos(&cursor);
            if (!playlistDragActive_ &&
                (std::abs(cursor.x - playlistDragOrigin_.x) > ui::Scale(4, dpi_) ||
                    std::abs(cursor.y - playlistDragOrigin_.y) > ui::Scale(4, dpi_))) {
                playlistDragActive_ = true;
                SetCapture(playlistBox_);
            }
            if (playlistDragActive_) {
                const int edge = ui::Scale(14, dpi_);
                const int mouseY = GET_Y_LPARAM(message.lParam);
                RECT client{};
                GetClientRect(playlistBox_, &client);
                const int top = static_cast<int>(SendMessageW(playlistBox_, LB_GETTOPINDEX, 0, 0));
                if (mouseY < edge) {
                    SetPlaylistTopIndex(top - 1);
                } else if (mouseY > client.bottom - edge) {
                    SetPlaylistTopIndex(top + 1);
                }
                const LRESULT hit = SendMessageW(playlistBox_, LB_ITEMFROMPOINT, 0, message.lParam);
                const int item = HIWORD(hit) == 0 ? static_cast<int>(LOWORD(hit)) : -1;
                if (item != playlistDragHoverIndex_) {
                    playlistDragHoverIndex_ = item;
                    InvalidateRect(playlistBox_, nullptr, FALSE);
                }
                return true;
            }
        } else if (message.message == WM_LBUTTONUP && playlistDragPending_) {
            if (playlistDragActive_) {
                const int count = static_cast<int>(SendMessageW(playlistBox_, LB_GETCOUNT, 0, 0));
                const LRESULT hit = SendMessageW(playlistBox_, LB_ITEMFROMPOINT, 0, message.lParam);
                int target = HIWORD(hit) == 0 ? static_cast<int>(LOWORD(hit)) : -1;
                std::uint64_t beforeId = 0;
                if (target >= 0 && target < count) {
                    beforeId = static_cast<std::uint64_t>(
                        SendMessageW(playlistBox_, LB_GETITEMDATA, target, 0));
                    // 落在被拖拽曲目上时，继续向后寻找第一个未拖拽的目标；找不到则追加到末尾。
                    while (beforeId != 0 && std::find(playlistDragIds_.begin(), playlistDragIds_.end(),
                        beforeId) != playlistDragIds_.end()) {
                        ++target;
                        if (target >= count) {
                            beforeId = 0;
                            break;
                        }
                        beforeId = static_cast<std::uint64_t>(
                            SendMessageW(playlistBox_, LB_GETITEMDATA, target, 0));
                    }
                }
                const bool changed = playlist_.Reorder(playlistDragIds_, beforeId);
                if (GetCapture() == playlistBox_) {
                    ReleaseCapture();
                }
                playlistDragPending_ = false;
                playlistDragActive_ = false;
                playlistDragHoverIndex_ = -1;
                playlistDragIds_.clear();
                if (changed) {
                    RefreshPlaylist(false);
                    InvalidateRect(playlistBox_, nullptr, FALSE);
                    SaveSettingsNow();
                }
                return true;
            }
            playlistDragPending_ = false;
            playlistDragIds_.clear();
        }
    }

    if (message.message == WM_MOUSEWHEEL &&
        (message.hwnd == playlistBox_ || message.hwnd == playlistWindow_)) {
        hoveredPlaylistItem_ = -1;
        UpdatePlaylistTooltip(-1);
        const int top = static_cast<int>(SendMessageW(playlistBox_, LB_GETTOPINDEX, 0, 0));
        const int direction = GET_WHEEL_DELTA_WPARAM(message.wParam) > 0 ? -1 : 1;
        SetPlaylistTopIndex(top + direction * 3);
        return true;
    }

    // F10 在 Windows 中通过 WM_SYSKEYDOWN 下发，需单独拦截，否则会被当作菜单键吞掉。
    if (message.message == WM_SYSKEYDOWN && message.wParam == VK_F10) {
        ToggleDesktopLyrics();
        return true;
    }

    if (message.message == WM_KEYDOWN) {
        // 全部快捷键统一使用 F1~F12，避免与输入框组合键冲突。
        switch (message.wParam) {
        case VK_F1:
            TogglePlayback();
            return true;
        case VK_F2:
            PlayPrevious();
            return true;
        case VK_F3:
            PlayNext();
            return true;
        case VK_F4:
            settings_.volume = std::clamp(settings_.volume - 5, 0, 100);
            SendMessageW(volumeSlider_, TBM_SETPOS, TRUE, settings_.volume);
            UpdateVolumeFromSlider();
            SaveSettingsNow();
            return true;
        case VK_F5:
            settings_.volume = std::clamp(settings_.volume + 5, 0, 100);
            SendMessageW(volumeSlider_, TBM_SETPOS, TRUE, settings_.volume);
            UpdateVolumeFromSlider();
            SaveSettingsNow();
            return true;
        case VK_F6:
            settings_.isMuted = !settings_.isMuted;
            audio_->SetMuted(settings_.isMuted);
            UpdateTransportState();
            SaveSettingsNow();
            return true;
        case VK_F7:
            TogglePanel(PanelKind::Equalizer);
            return true;
        case VK_F8:
            AddFilesDialog();
            return true;
        case VK_F9:
            AddFolderDialog();
            return true;
        case VK_F10:
            ToggleDesktopLyrics();
            return true;
        case VK_F11:
            ToggleFullscreenLyrics();
            return true;
        case VK_F12:
            // F12 在打开与关闭设置之间切换。
            if (settingsDialog_ != nullptr && IsWindow(settingsDialog_)) {
                PostMessageW(settingsDialog_, WM_CLOSE, 0, 0);
            } else {
                ShowSettingsDialog();
            }
            return true;
        default:
            break;
        }
    }

    // 设置对话框为非模态，Tab / 回车 / Esc 交给对话框自身处理。
    if (settingsDialog_ != nullptr && IsWindow(settingsDialog_) &&
        IsDialogMessageW(settingsDialog_, &message)) {
        return true;
    }
    // 歌词搜索窗口同样按对话框处理键盘消息。
    if (lyricsSearchDialog_ != nullptr && IsWindow(lyricsSearchDialog_) &&
        IsDialogMessageW(lyricsSearchDialog_, &message)) {
        return true;
    }
    return IsDialogMessageW(hwnd_, &message) != FALSE;
}

bool MainWindow::SetHandCursorForClickableArea(HWND source) {
    const auto useHand = []() {
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return true;
    };
    const HWND controls[] = { pinButton_, miniButton_, minimizeButton_, closeButton_, logoButton_,
        addFilesButton_, addFolderButton_, removeButton_, clearButton_, lyricsButton_, listButton_, equalizerButton_,
        previousButton_, playButton_, stopButton_, nextButton_, muteButton_, modeCombo_, seekSlider_, volumeSlider_,
        equalizerEnabledButton_, equalizerResetButton_, equalizerPresetCombo_ };
    for (HWND control : controls) {
        if (source == control && control != nullptr && IsWindowEnabled(control)) {
            return useHand();
        }
    }
    for (HWND slider : equalizerSliders_) {
        if (source == slider && slider != nullptr && IsWindowEnabled(slider)) {
            return useHand();
        }
    }

    POINT point{};
    GetCursorPos(&point);
    if (source == playlistBox_) {
        ScreenToClient(playlistBox_, &point);
        const LRESULT hit = SendMessageW(playlistBox_, LB_ITEMFROMPOINT, 0, MAKELPARAM(point.x, point.y));
        const int item = HIWORD(hit) == 0 ? static_cast<int>(LOWORD(hit)) : -1;
        if (item >= 0 && item < static_cast<int>(SendMessageW(playlistBox_, LB_GETCOUNT, 0, 0))) {
            return useHand();
        }
    }

    if (source == hwnd_) {
        ScreenToClient(hwnd_, &point);
        if (PtInRect(&minimizeIconRect_, point) || PtInRect(&closeIconRect_, point)) {
            return useHand();
        }
        if (icon_ != nullptr) {
            const int iconX = skin_.IsLoaded() ? (miniMode_ ? 2 : 6) : (miniMode_ ? 3 : 8);
            const RECT iconRect{ titleRect_.left + ui::Scale(iconX, dpi_), titleRect_.top + ui::Scale(4, dpi_),
                titleRect_.left + ui::Scale(iconX + 16, dpi_), titleRect_.top + ui::Scale(20, dpi_) };
            if (PtInRect(&iconRect, point)) {
                return useHand();
            }
        }
    }

    if (source == lyricsWindow_ || source == playlistWindow_ || source == equalizerWindow_) {
        ScreenToClient(source, &point);
        RECT client{};
        GetClientRect(source, &client);
        const int border = ui::Scale(5, dpi_);
        const bool resizable = source == lyricsWindow_ || source == playlistWindow_;
        if (resizable && (point.x < border || point.x >= client.right - border ||
            point.y < border || point.y >= client.bottom - border)) {
            return false;
        }
        if (point.y >= 0 && point.y < ui::Scale(20, dpi_) &&
            point.x >= client.right - ui::Scale(22, dpi_)) {
            return useHand();
        }
        if (source == playlistWindow_) {
            const RECT header = PlaylistHeaderRect();
            if (PtInRect(&header, point)) {
                return useHand();
            }
            // 标题栏左侧图标：+(0..22) 新建列表、放大镜(22..44) 搜索歌曲、i(44..70) 歌曲信息弹窗。
            // 三处都是点击区，鼠标移上去都应显示小手光标。
            if (point.y >= 0 && point.y < ui::Scale(20, dpi_) &&
                point.x >= 0 && point.x < ui::Scale(70, dpi_)) {
                return useHand();
            }
            const int sidebarTop = skin_.IsLoaded() ? ui::Scale(24, dpi_) : ui::Scale(20, dpi_);
            if (point.x >= 0 && point.x < ui::Scale(64, dpi_) && point.y >= sidebarTop) {
                const int index = (point.y - sidebarTop) / ui::Scale(22, dpi_);
                if (index >= 0 && index < static_cast<int>(settings_.playlists.size())) {
                    return useHand();
                }
            }
        }
    }
    return false;
}

LRESULT CALLBACK MainWindow::WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    MainWindow* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<MainWindow*>(create->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self != nullptr) {
        return self->HandleMessage(message, wParam, lParam);
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK MainWindow::PanelProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    MainWindow* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<MainWindow*>(create->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self == nullptr) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    switch (message) {
    case WM_NCCALCSIZE:
        if (wParam == TRUE) {
            return 0;
        }
        break;

    case WM_NCPAINT:
        return 0;

    case WM_NCRBUTTONUP:
        // 迷你歌词条整条按标题栏（HTCAPTION）处理，右键不会产生 WM_CONTEXTMENU，
        // 这里补上右键菜单，保证迷你模式下也能编辑/搜索歌词。
        if (self->miniMode_ && hwnd == self->lyricsWindow_ && wParam == HTCAPTION) {
            POINT screen{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            self->ShowLyricsContextMenu(screen);
            return 0;
        }
        break;

    case WM_MOUSEACTIVATE:
        // 播放器已在前台时，点击面板不切换激活窗口，避免第一次点击只激活而不执行功能；
        // 播放器不在前台时正常激活，确保点击能立即生效并显示到最前。
        // 歌词编辑模式下需要激活歌词窗口，否则内嵌编辑框无法获得键盘输入。
        if (GetWindowThreadProcessId(GetForegroundWindow(), nullptr) == GetCurrentThreadId()) {
            return (hwnd == self->equalizerWindow_ ||
                (hwnd == self->lyricsWindow_ && self->lyricsEditor_ != nullptr)) ?
                MA_ACTIVATE : MA_NOACTIVATE;
        }
        return MA_ACTIVATE;

    case WM_NCHITTEST: {
        POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ScreenToClient(hwnd, &point);
        RECT client{};
        GetClientRect(hwnd, &client);
        if (self->miniMode_ && hwnd == self->lyricsWindow_) {
            const int border = ui::Scale(5, self->dpi_);
            if (point.x >= 0 && point.x < border) {
                return HTLEFT;
            }
            if (point.x >= client.right - border && point.x < client.right) {
                return HTRIGHT;
            }
            return HTCAPTION;
        }
        const bool resizable = hwnd == self->lyricsWindow_ || hwnd == self->playlistWindow_;
        if (resizable) {
            const int border = ui::Scale(5, self->dpi_);
            const bool left = point.x >= 0 && point.x < border;
            const bool right = point.x >= client.right - border && point.x < client.right;
            const bool top = point.y >= 0 && point.y < border;
            const bool bottom = point.y >= client.bottom - border && point.y < client.bottom;
            if (top && left) return HTTOPLEFT;
            if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            if (top) return HTTOP;
            if (bottom) return HTBOTTOM;
        }
        if (point.y >= 0 && point.y < ui::Scale(20, self->dpi_)) {
            if (hwnd == self->playlistWindow_ && point.x >= 0 && point.x < ui::Scale(70, self->dpi_)) {
                return HTCLIENT;
            }
            // 图钉(置顶)区和关闭区都按客户区处理，让点击进入 WM_LBUTTONDOWN；
            // 皮肤模式下歌词/播放列表的图钉命中区左扩到 right-40，图标仍画在 right-27..right-10。
            if (self->skin_.IsLoaded() &&
                (hwnd == self->lyricsWindow_ || hwnd == self->playlistWindow_) &&
                point.x >= client.right - ui::Scale(40, self->dpi_) &&
                point.x < client.right) {
                return HTCLIENT;
            }
            if (self->skin_.IsLoaded() && hwnd == self->equalizerWindow_ &&
                point.x >= client.right - ui::Scale(22, self->dpi_)) {
                return HTCLIENT;
            }
            return point.x >= client.right - ui::Scale(22, self->dpi_) ? HTCLIENT : HTCAPTION;
        }
        return HTCLIENT;
    }

    case WM_LBUTTONDOWN: {
        const int x = GET_X_LPARAM(lParam);
        const int y = GET_Y_LPARAM(lParam);
        if (hwnd == self->lyricsWindow_ && self->lyricsEditor_ != nullptr &&
            y >= ui::Scale(20, self->dpi_) && y < ui::Scale(42, self->dpi_)) {
            const POINT point{ x, y };
            const auto buttons = self->LyricsEditorButtonRects();
            for (int index = 0; index < 6; ++index) {
                if (!PtInRect(&buttons[static_cast<std::size_t>(index)], point)) {
                    continue;
                }
                switch (index) {
                case 0: self->CloseLyricsEditor(false); break;
                case 1: self->SaveLyricsEditor(); break;
                case 2: self->InsertLyricsTimeTag(); break;
                case 3: self->SeekBySeconds(-5.0); break;
                case 4: self->TogglePlayback(); break;
                case 5: self->SeekBySeconds(5.0); break;
                default: break;
                }
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        RECT client{};
        GetClientRect(hwnd, &client);
        // 皮肤模式歌词/播放列表右上角的“人头”图标就是关闭按钮：绘制于 right-27..right-10, y=4..23。
        // 点击热区往左扩展到 right-40，点在人头图标及其左侧都能关闭窗口。
        if (self->skin_.IsLoaded() &&
            (hwnd == self->lyricsWindow_ || hwnd == self->playlistWindow_) &&
            x >= client.right - ui::Scale(40, self->dpi_) &&
            x < client.right - ui::Scale(10, self->dpi_) &&
            y >= ui::Scale(4, self->dpi_) && y < ui::Scale(23, self->dpi_)) {
            if (hwnd == self->playlistWindow_ && self->playlistSearchActive_) {
                self->ClosePlaylistSearchPopup();
            }
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        // 关闭图标：皮肤模式下只有均衡器画了 right-22..right-5 (y=4..23) 的图片关闭图标；
        // 皮肤模式的歌词/播放列表用上面的“人头”图标关闭，这里不再另设关闭区，避免重复。
        // 经典模式三面板都画 right-22..right (y=0..20) 的文字 ×。点击区与图标一一对应。
        if (!self->skin_.IsLoaded() || hwnd == self->equalizerWindow_) {
            const bool skinClose = self->skin_.IsLoaded();
            const int closeLeft = client.right - ui::Scale(22, self->dpi_);
            const int closeRight = skinClose
                ? client.right - ui::Scale(5, self->dpi_) : client.right;
            const int closeTop = skinClose ? ui::Scale(4, self->dpi_) : 0;
            const int closeBottom = skinClose ? ui::Scale(23, self->dpi_) : ui::Scale(20, self->dpi_);
            if (x >= closeLeft && x < closeRight && y >= closeTop && y < closeBottom) {
                if (hwnd == self->playlistWindow_ && self->playlistSearchActive_) {
                    self->ClosePlaylistSearchPopup();
                }
                ShowWindow(hwnd, SW_HIDE);
                return 0;
            }
        }
        if (hwnd == self->playlistWindow_ && y >= 0 && y < ui::Scale(20, self->dpi_) &&
            x >= ui::Scale(22, self->dpi_) && x < ui::Scale(44, self->dpi_)) {
            self->TogglePlaylistSearch();
            return 0;
        }
        if (hwnd == self->playlistWindow_ && y >= 0 && y < ui::Scale(20, self->dpi_) &&
            x >= ui::Scale(44, self->dpi_) && x < ui::Scale(70, self->dpi_)) {
            self->settings_.trackInfoPopup = !self->settings_.trackInfoPopup;
            if (!self->settings_.trackInfoPopup) {
                self->UpdatePlaylistTooltip(-1);
            }
            self->SaveSettingsNow();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (hwnd == self->playlistWindow_ && y >= 0 && y < ui::Scale(20, self->dpi_) &&
            x >= 0 && x < ui::Scale(22, self->dpi_)) {
            self->CreatePlaylist();
            return 0;
        }
        if (hwnd == self->playlistWindow_) {
            const POINT point{ x, y };
            const RECT header = self->PlaylistHeaderRect();
            if (PtInRect(&header, point)) {
                const int column = self->PlaylistColumnAt(point);
                if (column >= 0) {
                    self->SortPlaylistColumn(column);
                }
                return 0;
            }
        }
        if (hwnd == self->playlistWindow_ && x >= 0 && x < ui::Scale(64, self->dpi_) &&
            y >= (self->skin_.IsLoaded() ? ui::Scale(24, self->dpi_) : ui::Scale(20, self->dpi_))) {
            const int sidebarTop = self->skin_.IsLoaded() ? ui::Scale(24, self->dpi_) : ui::Scale(20, self->dpi_);
            const int index = (y - sidebarTop) / ui::Scale(22, self->dpi_);
            if (index >= 0 && index < static_cast<int>(self->settings_.playlists.size())) {
                self->SwitchPlaylist(index);
            }
            return 0;
        }
        if (hwnd == self->playlistWindow_) {
            const POINT point{ x, y };
            const RECT track = self->PlaylistScrollTrack();
            const RECT thumb = self->PlaylistScrollThumb();
            if (thumb.bottom > thumb.top && PtInRect(&track, point)) {
                if (PtInRect(&thumb, point)) {
                    self->playlistScrollDragging_ = true;
                    self->playlistScrollGrabOffset_ = y - thumb.top;
                    SetCapture(hwnd);
                } else {
                    const int direction = y < thumb.top ? -1 : 1;
                    const int top = static_cast<int>(SendMessageW(self->playlistBox_, LB_GETTOPINDEX, 0, 0));
                    self->SetPlaylistTopIndex(top + direction * self->PlaylistVisibleCount());
                }
                return 0;
            }
        }
        break;
    }

    case WM_LBUTTONDBLCLK: {
        const int x = GET_X_LPARAM(lParam);
        const int y = GET_Y_LPARAM(lParam);
        if (hwnd == self->playlistWindow_ && x >= 0 && x < ui::Scale(64, self->dpi_) &&
            y >= ui::Scale(20, self->dpi_)) {
            const int index = (y - ui::Scale(20, self->dpi_)) / ui::Scale(22, self->dpi_);
            if (index >= 0 && index < static_cast<int>(self->settings_.playlists.size())) {
                self->RenamePlaylist(index);
            }
            return 0;
        }
        break;
    }

    case WM_MOUSEMOVE:
        if (hwnd == self->playlistWindow_ && self->playlistScrollDragging_) {
            const RECT track = self->PlaylistScrollTrack();
            const RECT thumb = self->PlaylistScrollThumb();
            const int travel = Height(track) - Height(thumb);
            const int maxTop = self->PlaylistMaxTopIndex();
            if (travel > 0 && maxTop > 0) {
                // 钳制 y 到轨道范围，确保拖到最底端时 top 精确等于 maxTop，
                // 避免整数除法导致最后一首音乐滚不到底。
                const int rawY = GET_Y_LPARAM(lParam) - self->playlistScrollGrabOffset_ - track.top;
                const int y = std::clamp(rawY, 0, travel);
                const int top = y >= travel ? maxTop :
                    static_cast<int>(static_cast<long long>(y) * maxTop / travel);
                self->SetPlaylistTopIndex(top);
            }
            return 0;
        }
        break;

    case WM_RBUTTONUP: {
        if (hwnd != self->playlistWindow_) {
            break;
        }
        const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        if (point.x < 0 || point.x >= ui::Scale(64, self->dpi_) || point.y < ui::Scale(20, self->dpi_)) {
            break;
        }
        const int index = (point.y - ui::Scale(20, self->dpi_)) / ui::Scale(22, self->dpi_);
        if (index < 0 || index >= static_cast<int>(self->settings_.playlists.size())) {
            return 0;
        }
        HMENU menu = CreatePopupMenu();
        if (menu == nullptr) {
            return 0;
        }
        AppendMenuW(menu, MF_STRING, IDM_RENAME_PLAYLIST, L"重命名播放列表");
        AppendMenuW(menu, MF_STRING, IDM_DELETE_PLAYLIST, L"删除播放列表");
        POINT screenPoint = point;
        ClientToScreen(hwnd, &screenPoint);
        SetForegroundWindow(hwnd);
        const UINT command = TrackPopupMenu(menu,
            TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
            screenPoint.x, screenPoint.y, 0, hwnd, nullptr);
        DestroyMenu(menu);
        if (command == IDM_RENAME_PLAYLIST) {
            self->RenamePlaylist(index);
        } else if (command == IDM_DELETE_PLAYLIST) {
            self->DeletePlaylist(index);
        }
        return 0;
    }

    case WM_LBUTTONUP:
        if (self->playlistScrollDragging_) {
            self->playlistScrollDragging_ = false;
            ReleaseCapture();
            return 0;
        }
        break;

    case WM_CAPTURECHANGED:
        self->playlistScrollDragging_ = false;
        return 0;

    case WM_SYSCOMMAND: {
        const UINT command = static_cast<UINT>(wParam & 0xFFF0);
        if (command == SC_MAXIMIZE ||
            (command == SC_SIZE && hwnd != self->lyricsWindow_ && hwnd != self->playlistWindow_)) {
            return 0;
        }
        break;
    }

    case WM_CLOSE:
        ShowWindow(hwnd, SW_HIDE);
        return 0;

    case WM_WINDOWPOSCHANGING: {
        auto* position = reinterpret_cast<WINDOWPOS*>(lParam);
        if ((position->flags & SWP_NOMOVE) != 0 ||
            (self->miniMode_ && hwnd != self->lyricsWindow_) || self->closing_ ||
            self->movingAttachedPanels_ || !IsWindowVisible(hwnd) || self->hwnd_ == nullptr) {
            return 0;
        }
        RECT mainBounds{};
        GetWindowRect(self->hwnd_, &mainBounds);
        const RECT workArea = WorkAreaForMonitor(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
        const int threshold = ui::Scale(12, self->dpi_);
        const auto snap = [threshold](int value, const std::vector<int>& candidates) {
            int result = value;
            int closest = threshold + 1;
            for (int candidate : candidates) {
                const int distance = value >= candidate ? value - candidate : candidate - value;
                if (distance < closest) {
                    closest = distance;
                    result = candidate;
                }
            }
            return result;
        };
        std::vector<int> xCandidates{ mainBounds.left, mainBounds.right,
            mainBounds.left - position->cx, mainBounds.right - position->cx,
            workArea.left, workArea.right - position->cx };
        std::vector<int> yCandidates{ mainBounds.top, mainBounds.bottom,
            mainBounds.top - position->cy, mainBounds.bottom - position->cy,
            workArea.top, workArea.bottom - position->cy };
        // 与其他已显示面板的边缘/下角对齐（歌词与播放列表靠近时自动贴齐）。
        std::vector<int> bottomCandidates;
        for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
            HWND other = self->PanelHandle(kind);
            if (other == nullptr || other == hwnd || !IsWindowVisible(other)) {
                continue;
            }
            RECT otherBounds{};
            if (!GetWindowRect(other, &otherBounds)) {
                continue;
            }
            xCandidates.push_back(otherBounds.left);
            xCandidates.push_back(otherBounds.right);
            xCandidates.push_back(otherBounds.left - position->cx);
            xCandidates.push_back(otherBounds.right - position->cx);
            yCandidates.push_back(otherBounds.top);
            yCandidates.push_back(otherBounds.bottom);
            yCandidates.push_back(otherBounds.top - position->cy);
            yCandidates.push_back(otherBounds.bottom - position->cy);
            bottomCandidates.push_back(otherBounds.bottom - position->cy);
        }
        // 优先对齐下边缘：两个面板的下角靠近时贴齐，而不是吸到上边缘。
        int bottomSnap = position->y;
        int bottomDistance = threshold + 1;
        for (int candidate : bottomCandidates) {
            const int distance = position->y >= candidate ?
                position->y - candidate : candidate - position->y;
            if (distance < bottomDistance) {
                bottomDistance = distance;
                bottomSnap = candidate;
            }
        }
        position->x = snap(position->x, xCandidates);
        // 歌词/播放列表窗口拖动时：下角贴近其他面板或主窗口底边则向下拉长对齐，顶部保持不动。
        bool stretched = false;
        if (self->panelMoving_ &&
            (hwnd == self->lyricsWindow_ || hwnd == self->playlistWindow_)) {
            std::vector<int> bottomTargets{ mainBounds.bottom };
            for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
                HWND other = self->PanelHandle(kind);
                if (other == nullptr || other == hwnd || !IsWindowVisible(other)) {
                    continue;
                }
                RECT otherBounds{};
                if (GetWindowRect(other, &otherBounds)) {
                    bottomTargets.push_back(otherBounds.bottom);
                }
            }
            const int bottom = position->y + position->cy;
            int bestDistance = threshold + 1;
            int bestHeight = position->cy;
            for (int candidate : bottomTargets) {
                const int delta = candidate - bottom;
                const int distance = delta >= 0 ? delta : -delta;
                // 对齐主窗口底边时允许双向微调；对齐其他面板时只向下拉长。
                const bool allowShrink = candidate == mainBounds.bottom;
                if ((delta > 0 || allowShrink) && distance < bestDistance &&
                    candidate <= workArea.bottom &&
                    candidate - position->y >= ui::Scale(80, self->dpi_)) {
                    bestDistance = distance;
                    bestHeight = candidate - position->y;
                }
            }
            // 高度贴近主窗口高度时，同样吸附到相同高度（顶部保持不动）。
            const int mainHeight = mainBounds.bottom - mainBounds.top;
            const int heightDistance = position->cy >= mainHeight ?
                position->cy - mainHeight : mainHeight - position->cy;
            if (mainHeight >= ui::Scale(80, self->dpi_) && heightDistance < bestDistance) {
                bestDistance = heightDistance;
                bestHeight = mainHeight;
            }
            // 顶部与主窗口对齐且横向靠近时，直接把高度对齐到主窗口（播放列表默认更高也能吸附）。
            const bool topNearMain = position->y >= mainBounds.top - threshold &&
                position->y <= mainBounds.top + threshold;
            const bool horizontallyNear = position->x < mainBounds.right + threshold &&
                position->x + position->cx > mainBounds.left - threshold;
            if (topNearMain && horizontallyNear &&
                heightDistance <= ui::Scale(64, self->dpi_) &&
                mainHeight >= ui::Scale(80, self->dpi_)) {
                bestDistance = 0;
                bestHeight = mainHeight;
            }
            if (bestDistance <= threshold) {
                // 高度确有变化时视为已拉伸（保持顶部不动）；高度未变则继续做边缘吸附。
                if (bestHeight != position->cy) {
                    position->cy = bestHeight;
                    stretched = true;
                }
            }
        }
        if (!stretched) {
            if (hwnd != self->lyricsWindow_) {
                position->y = bottomDistance <= threshold ? bottomSnap : snap(position->y, yCandidates);
            } else {
                // 歌词窗口吸附主窗口时与播放列表一致；吸附其他面板时保持顶部不动。
                const std::vector<int> mainYCandidates{ mainBounds.top, mainBounds.bottom,
                    mainBounds.top - position->cy, mainBounds.bottom - position->cy,
                    workArea.top, workArea.bottom - position->cy };
                position->y = snap(position->y, mainYCandidates);
            }
        }
        const RECT proposed{ position->x, position->y,
            position->x + position->cx, position->y + position->cy };
        for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
            if (self->PanelHandle(kind) == hwnd) {
                self->UpdatePanelAttachment(kind, proposed);
                break;
            }
        }
        return 0;
    }

    case WM_SIZE:
        self->LayoutPanel(hwnd);
        return 0;

    case WM_ENTERSIZEMOVE:
        // 用户正在拖动/缩放面板，允许靠近边缘时自动拉伸对齐。
        self->panelMoving_ = true;
        return 0;

    case WM_EXITSIZEMOVE: {
        self->panelMoving_ = false;
        RECT bounds{};
        GetWindowRect(hwnd, &bounds);
        for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
            if (self->PanelHandle(kind) == hwnd) {
                self->UpdatePanelAttachment(kind, bounds);
                if (self->miniMode_ && kind == PanelKind::Lyrics) {
                    self->RememberMiniLyricsLayout();
                }
                break;
            }
        }
        return 0;
    }

    case WM_PAINT:
        self->PaintPanel(hwnd);
        return 0;

    case ui::WmSliderBackground:
        return self->PaintSliderBackground(hwnd, reinterpret_cast<HDC>(wParam),
            reinterpret_cast<HWND>(lParam)) ? TRUE : FALSE;

    case WM_ERASEBKGND:
        return 1;

    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        if (hwnd == self->lyricsWindow_) {
            if (self->miniMode_) {
                info->ptMinTrackSize.x = ui::Scale(200, self->dpi_);
                info->ptMinTrackSize.y = ui::Scale(25, self->dpi_);
                info->ptMaxTrackSize.y = info->ptMinTrackSize.y;
            } else {
                info->ptMinTrackSize.x = ui::Scale(270, self->dpi_);
                info->ptMinTrackSize.y = ui::Scale(168, self->dpi_);
            }
        } else if (hwnd == self->playlistWindow_) {
            info->ptMinTrackSize.x = ui::Scale(270, self->dpi_);
            info->ptMinTrackSize.y = ui::Scale(110, self->dpi_);
        } else if (hwnd == self->equalizerWindow_) {
            info->ptMinTrackSize.x = ui::Scale(270, self->dpi_);
            info->ptMinTrackSize.y = ui::Scale(168, self->dpi_);
            info->ptMaxTrackSize = info->ptMinTrackSize;
        } else {
            break;
        }
        return 0;
    }

    case WM_DRAWITEM:
    case WM_MEASUREITEM:
    case WM_COMMAND:
    case WM_CONTEXTMENU:
    case WM_NOTIFY:
    case WM_VSCROLL:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLOREDIT:
        if (self->hwnd_ != nullptr && !self->closing_) {
            return SendMessageW(self->hwnd_, message, wParam, lParam);
        }
        return 0;

    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        if (hwnd == self->lyricsWindow_) {
            self->lyricsWindow_ = nullptr;
            self->lyricsEditor_ = nullptr;
        } else if (hwnd == self->playlistWindow_) {
            self->playlistWindow_ = nullptr;
            self->playlistBox_ = nullptr;
        } else if (hwnd == self->equalizerWindow_) {
            self->equalizerWindow_ = nullptr;
            self->equalizerEnabledButton_ = nullptr;
            self->equalizerResetButton_ = nullptr;
            self->equalizerPresetCombo_ = nullptr;
            self->equalizerSliders_.fill(nullptr);
        }
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void MainWindow::ShowInitialPanels() {
    if (closing_) {
        return;
    }
    // MSIX / Store 版由商店统一更新，不检查也不提示升级。
    if (!updateChecker_ && !IsStorePackage()) {
        updateChecker_ = std::make_unique<UpdateChecker>(hwnd_);
    }
    std::array<bool, 3> visible{ true, true, firstRun_ };
    for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
        const SavedWindowBounds* saved = nullptr;
        if (kind == PanelKind::Lyrics && settings_.lyricsWindow) {
            saved = &*settings_.lyricsWindow;
        } else if (kind == PanelKind::Playlist && settings_.playlistWindow) {
            saved = &*settings_.playlistWindow;
        } else if (kind == PanelKind::Equalizer && settings_.equalizerWindow) {
            saved = &*settings_.equalizerWindow;
        }
        if (saved != nullptr) {
            visible[static_cast<std::size_t>(kind)] = saved->visible;
        }
    }

    if (settings_.miniMode) {
        for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
            ShowWindow(PanelHandle(kind), SW_HIDE);
        }
        hasNormalWindowRect_ = GetWindowRect(hwnd_, &normalWindowRect_) != FALSE;
        ToggleMiniMode(false);
        if (settings_.miniLyricsWindow) {
            visible[static_cast<std::size_t>(PanelKind::Lyrics)] = settings_.miniLyricsWindow->visible;
        }
        panelsBeforeMini_ = visible;
        if (settings_.miniWindowX && settings_.miniWindowY) {
            RECT current{};
            GetWindowRect(hwnd_, &current);
            const RECT desired{ *settings_.miniWindowX, *settings_.miniWindowY,
                *settings_.miniWindowX + Width(current), *settings_.miniWindowY + Height(current) };
            const RECT workArea = WorkAreaForMonitor(
                MonitorFromRect(&desired, MONITOR_DEFAULTTONEAREST));
            const int x = std::clamp<int>(desired.left, workArea.left,
                std::max(workArea.left, workArea.right - Width(current)));
            const int y = std::clamp<int>(desired.top, workArea.top,
                std::max(workArea.top, workArea.bottom - Height(current)));
            SetWindowPos(hwnd_, nullptr, x, y, Width(current), Height(current),
                SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (visible[static_cast<std::size_t>(PanelKind::Lyrics)]) {
            ShowPanel(PanelKind::Lyrics, true);
        }
        return;
    }
    for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
        ShowPanel(kind, visible[static_cast<std::size_t>(kind)]);
    }
}

HWND MainWindow::PanelHandle(PanelKind kind) const {
    switch (kind) {
    case PanelKind::Lyrics: return lyricsWindow_;
    case PanelKind::Playlist: return playlistWindow_;
    case PanelKind::Equalizer: return equalizerWindow_;
    }
    return nullptr;
}

void MainWindow::TogglePanel(PanelKind kind) {
    HWND panel = PanelHandle(kind);
    if (panel != nullptr) {
        ShowPanel(kind, IsWindowVisible(panel) == FALSE);
        SaveSettingsNow();
    }
}

void MainWindow::ShowPanel(PanelKind kind, bool show) {
    HWND panel = PanelHandle(kind);
    if (panel == nullptr || closing_) {
        return;
    }
    if (!show) {
        if (kind == PanelKind::Playlist && playlistSearchActive_) {
            ClosePlaylistSearchPopup();
        }
        if (miniMode_ && kind == PanelKind::Lyrics && IsWindowVisible(panel)) {
            RememberMiniLyricsLayout();
            if (settings_.miniLyricsWindow) {
                settings_.miniLyricsWindow->visible = false;
            }
        }
        ShowWindow(panel, SW_HIDE);
        return;
    }
    if (miniMode_ && kind == PanelKind::Lyrics) {
        const std::size_t index = static_cast<std::size_t>(kind);
        RECT mainBounds{};
        RECT currentBounds{};
        GetWindowRect(hwnd_, &mainBounds);
        GetWindowRect(panel, &currentBounds);
        int x = mainBounds.left;
        int y = mainBounds.bottom;
        int width = std::max(ui::Scale(200, dpi_), settings_.miniLyricsWidth);
        bool attached = true;
        POINT offset{ 0, Height(mainBounds) };
        if (miniLyricsLayoutActive_) {
            x = currentBounds.left;
            y = currentBounds.top;
            width = std::max(ui::Scale(200, dpi_), Width(currentBounds));
            attached = panelAttached_[index];
            offset = panelOffsets_[index];
        } else if (settings_.miniLyricsWindow) {
            const SavedWindowBounds& saved = *settings_.miniLyricsWindow;
            width = std::max(ui::Scale(200, dpi_), saved.width);
            attached = saved.attached;
            offset = POINT{ saved.offsetX, saved.offsetY };
            if (attached) {
                x = mainBounds.left + offset.x;
                y = mainBounds.top + offset.y;
            } else {
                x = saved.x;
                y = saved.y;
            }
        }
        panelAttached_[index] = attached;
        panelOffsets_[index] = offset;
        miniLyricsLayoutActive_ = true;
        SetWindowPos(panel, nullptr, x, y, width, ui::Scale(25, dpi_),
            SWP_NOZORDER | SWP_NOACTIVATE);
    } else {
        RECT bounds{};
        GetWindowRect(panel, &bounds);
        const std::size_t index = static_cast<std::size_t>(kind);
        if (panelAttached_[index]) {
            RECT mainBounds{};
            GetWindowRect(hwnd_, &mainBounds);
            SetWindowPos(panel, nullptr,
                mainBounds.left + panelOffsets_[index].x,
                mainBounds.top + panelOffsets_[index].y,
                0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            GetWindowRect(panel, &bounds);
        }
        UpdatePanelAttachment(kind, bounds);
    }
    ShowWindow(panel, SW_SHOWNA);
    SetWindowPos(panel, settings_.alwaysOnTop ? HWND_TOPMOST : HWND_TOP,
        0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (kind == PanelKind::Lyrics) {
        AutoFitLyricsPanel();
        InvalidateRect(panel, nullptr, FALSE);
    } else if (kind == PanelKind::Equalizer) {
        UpdateEqualizerControls();
    }
}

void MainWindow::UpdatePanelAttachment(PanelKind kind, const RECT& bounds) {
    if (hwnd_ == nullptr) {
        return;
    }
    RECT mainBounds{};
    GetWindowRect(hwnd_, &mainBounds);
    const bool horizontalOverlap = std::min(bounds.right, mainBounds.right) > std::max(bounds.left, mainBounds.left);
    const bool verticalOverlap = std::min(bounds.bottom, mainBounds.bottom) > std::max(bounds.top, mainBounds.top);
    const bool beside = (bounds.right == mainBounds.left || bounds.left == mainBounds.right) && verticalOverlap;
    const bool aboveOrBelow = (bounds.bottom == mainBounds.top || bounds.top == mainBounds.bottom) && horizontalOverlap;
    const std::size_t index = static_cast<std::size_t>(kind);
    panelAttached_[index] = beside || aboveOrBelow;
    panelOffsets_[index] = POINT{ bounds.left - mainBounds.left, bounds.top - mainBounds.top };
}

void MainWindow::MoveAttachedPanels(const RECT* proposedMainBounds) {
    if (closing_ || hwnd_ == nullptr) {
        return;
    }
    RECT mainBounds{};
    if (proposedMainBounds != nullptr) {
        mainBounds = *proposedMainBounds;
    } else {
        GetWindowRect(hwnd_, &mainBounds);
    }
    movingAttachedPanels_ = true;
    for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
        if (miniMode_ && kind != PanelKind::Lyrics) {
            continue;
        }
        const std::size_t index = static_cast<std::size_t>(kind);
        HWND panel = PanelHandle(kind);
        if (panelAttached_[index] && panel != nullptr && IsWindowVisible(panel)) {
            SetWindowPos(panel, nullptr, mainBounds.left + panelOffsets_[index].x,
                mainBounds.top + panelOffsets_[index].y, 0, 0,
                SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    movingAttachedPanels_ = false;
}

void MainWindow::ApplyTopmost() {
    HWND insertAfter = settings_.alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST;
    constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
    if (hwnd_ != nullptr) {
        SetWindowPos(hwnd_, insertAfter, 0, 0, 0, 0, flags);
    }
    for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
        HWND panel = PanelHandle(kind);
        if (panel != nullptr) {
            SetWindowPos(panel, insertAfter, 0, 0, 0, 0, flags);
        }
    }
}

void MainWindow::MinimizeToTray() {
    if (minimizedToTray_ || hwnd_ == nullptr) {
        return;
    }
    UpdatePlaylistTooltip(-1);
    if (tooltip_ != nullptr) {
        SendMessageW(tooltip_, TTM_POP, 0, 0);
    }
    for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
        HWND panel = PanelHandle(kind);
        panelsBeforeTray_[static_cast<std::size_t>(kind)] = panel != nullptr && IsWindowVisible(panel);
    }

    minimizedToTray_ = true;
    if (!AddTrayIcon()) {
        minimizedToTray_ = false;
        ShowWindow(hwnd_, SW_MINIMIZE);
        return;
    }
    for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
        HWND panel = PanelHandle(kind);
        if (panel != nullptr) {
            ShowWindow(panel, SW_HIDE);
        }
    }
    ShowWindow(hwnd_, SW_HIDE);
}

void MainWindow::RestoreFromTray() {
    if (!minimizedToTray_) {
        return;
    }
    RemoveTrayIcon();
    minimizedToTray_ = false;
    ShowWindow(hwnd_, SW_SHOW);
    for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
        HWND panel = PanelHandle(kind);
        if (panel != nullptr && panelsBeforeTray_[static_cast<std::size_t>(kind)]) {
            ShowWindow(panel, SW_SHOWNA);
        }
    }
    SetForegroundWindow(hwnd_);
}

// 添加托盘图标；迷你模式与最小化到托盘共用。
bool MainWindow::AddTrayIcon() {
    if (trayIconVisible_) {
        return true;
    }
    if (icon_ == nullptr) {
        return false;
    }
    NOTIFYICONDATAW data{ sizeof(data) };
    data.hWnd = hwnd_;
    data.uID = IDI_APP_ICON;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    data.uCallbackMessage = WmAppTrayIcon;
    data.hIcon = icon_;
    wcscpy_s(data.szTip, AppTitle);
    if (!Shell_NotifyIconW(NIM_ADD, &data)) {
        return false;
    }
    trayIconVisible_ = true;
    return true;
}

void MainWindow::RemoveTrayIcon() {
    if (!trayIconVisible_) {
        return;
    }
    NOTIFYICONDATAW data{ sizeof(data) };
    data.hWnd = hwnd_;
    data.uID = IDI_APP_ICON;
    Shell_NotifyIconW(NIM_DELETE, &data);
    trayIconVisible_ = false;
}

void MainWindow::DestroyPanelWindows() {
    if (searchDialog_ != nullptr && IsWindow(searchDialog_)) {
        DestroyWindow(searchDialog_);
    }
    searchDialog_ = nullptr;
    searchCombo_ = nullptr;
    playlistSearchActive_ = false;
    for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
        HWND panel = PanelHandle(kind);
        if (panel != nullptr) {
            DestroyWindow(panel);
        }
    }
}

bool MainWindow::CreatePanelWindows() {
    RECT mainBounds{};
    GetWindowRect(hwnd_, &mainBounds);
    const HMONITOR monitor = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    const RECT workArea = WorkAreaForMonitor(monitor);

    const auto createPanel = [&](PanelKind kind, const wchar_t* title, int logicalWidth, int logicalHeight) -> HWND {
        const SavedWindowBounds* saved = nullptr;
        if (kind == PanelKind::Lyrics && settings_.lyricsWindow) {
            saved = &*settings_.lyricsWindow;
        } else if (kind == PanelKind::Playlist && settings_.playlistWindow) {
            saved = &*settings_.playlistWindow;
        } else if (kind == PanelKind::Equalizer && settings_.equalizerWindow) {
            saved = &*settings_.equalizerWindow;
        }

        int width = kind == PanelKind::Playlist ? Width(mainBounds) : ui::Scale(logicalWidth, dpi_);
        int height = ui::Scale(logicalHeight, dpi_);
        if (saved != nullptr && kind != PanelKind::Equalizer) {
            width = saved->width;
            height = saved->height;
        }
        int x = saved != nullptr ? saved->x : mainBounds.left;
        int y = saved != nullptr ? saved->y : mainBounds.top;
        if (saved == nullptr) {
            if (kind == PanelKind::Playlist) {
                y = mainBounds.bottom;
                if (y + height > workArea.bottom && mainBounds.top - height >= workArea.top) {
                    y = mainBounds.top - height;
                }
            } else if (kind == PanelKind::Lyrics) {
                x = mainBounds.right;
                if (x + width > workArea.right && mainBounds.left - width >= workArea.left) {
                    x = mainBounds.left - width;
                }
            } else if (firstRun_ && playlistWindow_ != nullptr) {
                // 首次安装：将均衡器整齐堆叠在播放列表下方，与主窗口联动。
                RECT playlistRect{};
                GetWindowRect(playlistWindow_, &playlistRect);
                x = playlistRect.left;
                y = playlistRect.bottom;
                if (y + height > workArea.bottom) {
                    // 垂直空间不足时，放到歌词窗口右侧。
                    RECT lyricsRect{};
                    GetWindowRect(lyricsWindow_, &lyricsRect);
                    x = lyricsRect.right;
                    y = lyricsRect.top;
                    if (x + width > workArea.right && lyricsRect.left - width >= workArea.left) {
                        x = lyricsRect.left - width;
                    }
                }
            } else {
                x = mainBounds.left + (Width(mainBounds) - width) / 2;
                y = mainBounds.top + (Height(mainBounds) - height) / 2;
            }
        }

        const RECT desired{ x, y, x + width, y + height };
        HMONITOR targetMonitor = saved != nullptr ? MonitorFromRect(&desired, MONITOR_DEFAULTTONULL) : monitor;
        if (targetMonitor == nullptr) {
            targetMonitor = MonitorFromRect(&desired, MONITOR_DEFAULTTONEAREST);
        }
        RECT targetWorkArea = workArea;
        MONITORINFO targetInfo{ sizeof(targetInfo) };
        if (targetMonitor != nullptr && GetMonitorInfoW(targetMonitor, &targetInfo)) {
            targetWorkArea = targetInfo.rcWork;
        }
        const int minWidth = std::min(ui::Scale(logicalWidth, dpi_), Width(targetWorkArea));
        const int minHeight = std::min(ui::Scale(logicalHeight, dpi_), Height(targetWorkArea));
        width = std::clamp(width, minWidth, Width(targetWorkArea));
        height = std::clamp(height, minHeight, Height(targetWorkArea));
        x = std::clamp<int>(x, targetWorkArea.left, std::max(targetWorkArea.left, targetWorkArea.right - width));
        y = std::clamp<int>(y, targetWorkArea.top, std::max(targetWorkArea.top, targetWorkArea.bottom - height));

        const DWORD extendedStyle = WS_EX_TOOLWINDOW | (settings_.alwaysOnTop ? WS_EX_TOPMOST : 0);
        const DWORD style = WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
        return CreateWindowExW(extendedStyle, PanelWindowClass, title, style, x, y, width, height,
            hwnd_, nullptr, instance_, this);
    };

    lyricsWindow_ = createPanel(PanelKind::Lyrics, L"歌词", 270, 168);
    playlistWindow_ = createPanel(PanelKind::Playlist, L"播放列表", 270, 200);
    equalizerWindow_ = createPanel(PanelKind::Equalizer, L"均衡器", 270, 168);
    if (lyricsWindow_ == nullptr || playlistWindow_ == nullptr || equalizerWindow_ == nullptr) {
        return false;
    }
    for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
        RECT bounds{};
        GetWindowRect(PanelHandle(kind), &bounds);
        const SavedWindowBounds* saved = nullptr;
        if (kind == PanelKind::Lyrics && settings_.lyricsWindow) {
            saved = &*settings_.lyricsWindow;
        } else if (kind == PanelKind::Playlist && settings_.playlistWindow) {
            saved = &*settings_.playlistWindow;
        } else if (kind == PanelKind::Equalizer && settings_.equalizerWindow) {
            saved = &*settings_.equalizerWindow;
        }
        const std::size_t index = static_cast<std::size_t>(kind);
        if (saved != nullptr && saved->attached) {
            panelAttached_[index] = true;
            panelOffsets_[index] = POINT{ saved->offsetX, saved->offsetY };
        } else if (firstRun_ && kind == PanelKind::Equalizer) {
            // 首次安装：均衡器堆叠在播放列表下方，跟随主窗口一起移动。
            panelAttached_[index] = true;
            panelOffsets_[index] = POINT{ bounds.left - mainBounds.left, bounds.top - mainBounds.top };
        } else {
            UpdatePanelAttachment(kind, bounds);
        }
    }
    if (SetParent(playlistBox_, playlistWindow_) == nullptr) {
        return false;
    }
    LayoutPanel(playlistWindow_);

    equalizerEnabledButton_ = CreateOwnerButton(equalizerWindow_, IDC_EQUALIZER_ENABLED,
        L"启用均衡器", normalFont_);
    if (equalizerEnabledButton_ == nullptr) {
        return false;
    }
    equalizerResetButton_ = CreateOwnerButton(equalizerWindow_, IDC_EQUALIZER_RESET, L"↺", normalFont_);
    if (equalizerResetButton_ == nullptr) {
        return false;
    }
    equalizerPresetCombo_ = CreateWindowExW(0, WC_COMBOBOXW, nullptr,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
        0, 0, 0, 0, equalizerWindow_, reinterpret_cast<HMENU>(IDC_EQUALIZER_PRESET), instance_, nullptr);
    if (equalizerPresetCombo_ == nullptr) {
        return false;
    }
    UseHandCursorForCombo(equalizerPresetCombo_);
    SendMessageW(equalizerPresetCombo_, WM_SETFONT, reinterpret_cast<WPARAM>(normalFont_), TRUE);
    for (const EqualizerPreset& preset : EqualizerPresets) {
        SendMessageW(equalizerPresetCombo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(preset.name));
    }
    SendMessageW(equalizerPresetCombo_, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), ui::Scale(18, dpi_));
    SendMessageW(equalizerPresetCombo_, CB_SETITEMHEIGHT, 0, ui::Scale(22, dpi_));
    for (int band = 0; band < MediaEnginePlayer::EqualizerBandCount; ++band) {
        HWND slider = ui::CreateEqualizerSliderControl(equalizerWindow_, IDC_EQUALIZER_SLIDER_BASE + band,
            instance_);
        if (slider == nullptr) {
            return false;
        }
        equalizerSliders_[static_cast<std::size_t>(band)] = slider;
        SendMessageW(slider, WM_SETFONT, reinterpret_cast<WPARAM>(normalFont_), TRUE);
        SendMessageW(slider, TBM_SETRANGEMIN, FALSE, -12);
        SendMessageW(slider, TBM_SETRANGEMAX, TRUE, 12);
        SendMessageW(slider, TBM_SETPAGESIZE, 0, 2);
        SendMessageW(slider, TBM_SETLINESIZE, 0, 1);
    }
    if (tooltip_ != nullptr) {
        const HWND equalizerControls[] = { equalizerEnabledButton_, equalizerResetButton_, equalizerPresetCombo_ };
        for (HWND control : equalizerControls) {
            TOOLINFOW tool{ sizeof(tool) };
            tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            tool.hwnd = hwnd_;
            tool.uId = reinterpret_cast<UINT_PTR>(control);
            tool.lpszText = LPSTR_TEXTCALLBACKW;
            SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
        }
        // 播放列表标题栏“＋”按钮的悬停提示。
        TOOLINFOW addTool{ sizeof(addTool) };
        addTool.uFlags = TTF_SUBCLASS;
        addTool.hwnd = playlistWindow_;
        addTool.uId = IDC_PLAYLIST_ADD_TOOL;
        addTool.rect = RECT{ 0, 0, ui::Scale(22, dpi_), ui::Scale(20, dpi_) };
        addTool.lpszText = LPSTR_TEXTCALLBACKW;
        SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&addTool));
        // 放大镜（搜索）与 i（歌曲信息）按钮的悬停提示。
        TOOLINFOW searchTool{ sizeof(searchTool) };
        searchTool.uFlags = TTF_SUBCLASS;
        searchTool.hwnd = playlistWindow_;
        searchTool.uId = IDC_PLAYLIST_SEARCH_TOOL;
        searchTool.rect = RECT{ ui::Scale(22, dpi_), 0, ui::Scale(44, dpi_), ui::Scale(20, dpi_) };
        searchTool.lpszText = LPSTR_TEXTCALLBACKW;
        SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&searchTool));
        TOOLINFOW infoTool{ sizeof(infoTool) };
        infoTool.uFlags = TTF_SUBCLASS;
        infoTool.hwnd = playlistWindow_;
        infoTool.uId = IDC_PLAYLIST_INFO_TOOL;
        infoTool.rect = RECT{ ui::Scale(44, dpi_), 0, ui::Scale(70, dpi_), ui::Scale(20, dpi_) };
        infoTool.lpszText = LPSTR_TEXTCALLBACKW;
        SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&infoTool));
    }
    UpdateEqualizerControls();
    LayoutEqualizer();
    UpdatePlaylistWindowTitle();
    return true;
}

void MainWindow::LayoutPanel(HWND panel) {
    RECT client{};
    GetClientRect(panel, &client);
    if (panel == playlistWindow_ && playlistBox_ != nullptr) {
        const int header = PlaylistHeaderHeight();
        if (skin_.IsLoaded()) {
            // 皮肤模式同样保留左侧播放列表栏与右侧滚动条轨道。
            const int sidebarWidth = ui::Scale(64, dpi_);
            const int border = ui::Scale(4, dpi_);
            const int scrollWidth = ui::Scale(10, dpi_);
            const int scrollGap = ui::Scale(2, dpi_);
            const int listLeft = sidebarWidth;
            const int listWidth = static_cast<int>(std::max(0L,
                client.right - static_cast<LONG>(sidebarWidth + border + scrollWidth + scrollGap)));
            const int titleArea = ui::Scale(24, dpi_);
            MoveControl(playlistBox_, listLeft, titleArea + header,
                listWidth,
                std::max(0L, client.bottom - static_cast<LONG>(titleArea + ui::Scale(7, dpi_) + header)));
        } else {
            const int titleHeight = ui::Scale(20, dpi_);
            const int border = ui::Scale(4, dpi_);
            const int scrollWidth = ui::Scale(10, dpi_);
            const int scrollGap = ui::Scale(2, dpi_);
            const int sidebarWidth = ui::Scale(64, dpi_);
            const int listWidth = static_cast<int>(std::max(0L,
                client.right - static_cast<LONG>(sidebarWidth + border + scrollWidth + scrollGap)));
            MoveControl(playlistBox_, sidebarWidth, titleHeight + header, listWidth,
                std::max(0L, client.bottom - static_cast<LONG>(titleHeight + border + header)));
        }
    } else if (panel == equalizerWindow_) {
        LayoutEqualizer();
    } else if (panel == lyricsWindow_) {
        if (miniMode_) {
            settings_.miniLyricsWidth = std::max(ui::Scale(200, dpi_), static_cast<int>(client.right));
        }
        if (lyricsEditor_ != nullptr) {
            const int top = static_cast<int>(ui::Scale(42, dpi_));
            MoveWindow(lyricsEditor_, static_cast<int>(ui::Scale(6, dpi_)), top,
                static_cast<int>(std::max(0L, client.right - static_cast<LONG>(ui::Scale(12, dpi_)))),
                static_cast<int>(std::max(0L, client.bottom - static_cast<LONG>(top + ui::Scale(6, dpi_)))),
                TRUE);
        }
        InvalidateRect(panel, nullptr, FALSE);
    }
}

int MainWindow::PlaylistVisibleCount() const {
    if (playlistBox_ == nullptr) {
        return 1;
    }
    RECT client{};
    GetClientRect(playlistBox_, &client);
    const LRESULT result = SendMessageW(playlistBox_, LB_GETITEMHEIGHT, 0, 0);
    const int itemHeight = result > 0 && result != LB_ERR ? static_cast<int>(result) : ui::Scale(30, dpi_);
    // 按“完整可见行数”计算，保证滚动到底部时最后一首音乐能完整显示出来，
    // 而不是被底边裁掉一半。
    return std::max(1, static_cast<int>(client.bottom) / std::max(1, itemHeight));
}

int MainWindow::PlaylistHeaderHeight() const {
    return ui::Scale(20, dpi_);
}

RECT MainWindow::PlaylistListRect() const {
    // 列表框相对播放列表面板客户区的位置。面板是无边框弹出窗口，
    // 两者屏幕坐标相减即为面板客户区坐标。
    RECT result{};
    if (playlistBox_ == nullptr || playlistWindow_ == nullptr) {
        return result;
    }
    RECT panel{};
    GetWindowRect(playlistBox_, &result);
    GetWindowRect(playlistWindow_, &panel);
    OffsetRect(&result, -panel.left, -panel.top);
    return result;
}

RECT MainWindow::PlaylistHeaderRect() const {
    RECT result = PlaylistListRect();
    if (result.right <= result.left) {
        return RECT{};
    }
    const int header = PlaylistHeaderHeight();
    result.bottom = result.top;
    result.top -= header;
    return result;
}

std::vector<RECT> MainWindow::PlaylistColumnRects() const {
    RECT client{};
    if (playlistBox_ != nullptr) {
        GetClientRect(playlistBox_, &client);
    }
    const int width = client.right;
    const int height = client.bottom;
    std::vector<RECT> rects(5);
    if (width <= 0) {
        return rects;
    }
    const int numberRight = ui::Scale(30, dpi_);
    const int durationWidth = ui::Scale(54, dpi_);
    const int rightMargin = ui::Scale(6, dpi_);
    const int durationLeft = std::max(numberRight, width - durationWidth);
    const int available = std::max(0, durationLeft - numberRight);
    rects[0] = RECT{ 0, 0, numberRight, height };
    rects[4] = RECT{ durationLeft, 0, std::max(durationLeft, width - rightMargin), height };
    if (available <= 0) {
        return rects;
    }
    const bool showArtist = available >= ui::Scale(220, dpi_);
    const bool showAlbum = available >= ui::Scale(360, dpi_);
    if (!showArtist) {
        rects[1] = RECT{ numberRight, 0, durationLeft, height };
    } else if (!showAlbum) {
        const int split = numberRight + available * 62 / 100;
        rects[1] = RECT{ numberRight, 0, split, height };
        rects[2] = RECT{ split, 0, durationLeft, height };
    } else {
        const int artistLeft = numberRight + available * 46 / 100;
        const int albumLeft = numberRight + available * 73 / 100;
        rects[1] = RECT{ numberRight, 0, artistLeft, height };
        rects[2] = RECT{ artistLeft, 0, albumLeft, height };
        rects[3] = RECT{ albumLeft, 0, durationLeft, height };
    }
    return rects;
}

int MainWindow::PlaylistColumnAt(POINT panelPoint) const {
    const RECT header = PlaylistHeaderRect();
    if (header.right <= header.left || !PtInRect(&header, panelPoint)) {
        return -1;
    }
    const int localX = panelPoint.x - header.left;
    const auto rects = PlaylistColumnRects();
    for (int column = 0; column < static_cast<int>(rects.size()); ++column) {
        const RECT& rect = rects[static_cast<std::size_t>(column)];
        if (rect.right > rect.left && localX >= rect.left && localX < rect.right) {
            return column;
        }
    }
    return -1;
}

void MainWindow::DrawPlaylistHeader(HDC dc, const RECT& client) const {
    RECT header = PlaylistHeaderRect();
    if (header.right <= header.left || header.bottom <= header.top) {
        return;
    }
    const SkinManager::Palette& palette = skin_.CurrentPalette();
    const COLORREF background = skin_.IsLoaded() ? palette.background : PanelTitleColor;
    const COLORREF muted = skin_.IsLoaded() ? palette.muted : RGB(166, 218, 239);
    const COLORREF accent = skin_.IsLoaded() ? palette.accent : TitleIconColor;
    const HBRUSH brush = CreateSolidBrush(background);
    // 表头背景铺满整行到面板右边缘：原来只填到列表框右缘，
    // 导致“时长”右侧的滚动轨道区露出面板底色，形成一块深色长方形。
    RECT headerFill = header;
    headerFill.right = client.right;
    FillRect(dc, &headerFill, brush);
    DeleteObject(brush);
    HPEN linePen = CreatePen(PS_SOLID, 1, skin_.IsLoaded() ? palette.border : PanelBorderColor);
    const HGDIOBJ oldPen = SelectObject(dc, linePen);
    // 横线从列标题左端一直连到面板右边缘（含右侧滚动条轨道区），
    // 避免“时长”之后出现一段断开的空白。
    MoveToEx(dc, header.left, header.bottom - 1, nullptr);
    LineTo(dc, client.right, header.bottom - 1);
    SelectObject(dc, oldPen);
    DeleteObject(linePen);

    const wchar_t* labels[] = { L"#", L"标题", L"歌手", L"专辑", L"时长" };
    const auto rects = PlaylistColumnRects();
    for (int column = 0; column < static_cast<int>(rects.size()); ++column) {
        const RECT& rect = rects[static_cast<std::size_t>(column)];
        if (rect.right <= rect.left) {
            continue;
        }
        RECT text{ header.left + rect.left + ui::Scale(3, dpi_), header.top,
            header.left + rect.right - ui::Scale(3, dpi_), header.bottom };
        std::wstring label = labels[column];
        if (column == settings_.playlistSortColumn) {
            label += settings_.playlistSortAscending ? L" ↑" : L" ↓";
        }
        const UINT format = (column == static_cast<int>(PlaylistColumn::Duration) ? DT_RIGHT : DT_LEFT) |
            DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS;
        ui::DrawText(dc, label, smallFont_, text,
            column == settings_.playlistSortColumn ? accent : muted, format);
    }
}

void MainWindow::SortPlaylistColumn(int column) {
    if (column < 0 || column > static_cast<int>(PlaylistColumn::Duration)) {
        return;
    }
    const bool ascending = !(settings_.playlistSortColumn == column && settings_.playlistSortAscending);
    settings_.playlistSortColumn = column;
    settings_.playlistSortAscending = ascending;
    playlist_.SortByColumn(static_cast<PlaylistColumn>(column), ascending);
    RefreshPlaylist(true);
    if (playlistWindow_ != nullptr) {
        InvalidateRect(playlistWindow_, nullptr, FALSE);
    }
    SaveSettingsNow();
}

int MainWindow::PlaylistMaxTopIndex() const {
    if (playlistBox_ == nullptr) {
        return 0;
    }
    const int count = static_cast<int>(SendMessageW(playlistBox_, LB_GETCOUNT, 0, 0));
    return std::max(0, count - PlaylistVisibleCount());
}

RECT MainWindow::PlaylistScrollTrack() const {
    if (playlistWindow_ == nullptr) {
        return RECT{};
    }
    RECT client{};
    GetClientRect(playlistWindow_, &client);
    const int width = ui::Scale(10, dpi_);
    // 滚动轨道从列表顶部（列标题行底边）开始，顶边直接取列表框的实际位置，
    // 与表头横线（列表顶边上方 1px）共用同一基准，滑块任何情况下都不会越过横线。
    const int top = std::max(0, static_cast<int>(PlaylistListRect().top));
    return RECT{ client.right - width, top,
        client.right, std::max(top, static_cast<int>(client.bottom) - ui::Scale(4, dpi_)) };
}

RECT MainWindow::PlaylistScrollThumb() const {
    const RECT track = PlaylistScrollTrack();
    const int maxTop = PlaylistMaxTopIndex();
    if (maxTop <= 0 || Height(track) <= 0) {
        return RECT{};
    }
    const int count = static_cast<int>(SendMessageW(playlistBox_, LB_GETCOUNT, 0, 0));
    const int visible = PlaylistVisibleCount();
    const int thumbHeight = std::min(Height(track),
        std::max(ui::Scale(18, dpi_), Height(track) * visible / std::max(1, count)));
    const int travel = std::max(0, Height(track) - thumbHeight);
    const int top = std::clamp(static_cast<int>(SendMessageW(playlistBox_, LB_GETTOPINDEX, 0, 0)), 0, maxTop);
    const int offset = static_cast<int>(static_cast<long long>(travel) * top / maxTop);
    return RECT{ track.left, track.top + offset, track.right, track.top + offset + thumbHeight };
}

void MainWindow::SetPlaylistTopIndex(int topIndex) {
    if (playlistBox_ == nullptr) {
        return;
    }
    topIndex = std::clamp(topIndex, 0, PlaylistMaxTopIndex());
    SendMessageW(playlistBox_, LB_SETTOPINDEX, topIndex, 0);
    if (playlistWindow_ != nullptr) {
        const RECT track = PlaylistScrollTrack();
        InvalidateRect(playlistWindow_, &track, FALSE);
    }
}

void MainWindow::LayoutEqualizer() {
    if (equalizerWindow_ == nullptr) {
        return;
    }
    RECT client{};
    GetClientRect(equalizerWindow_, &client);
    MoveControl(equalizerEnabledButton_, ui::Scale(9, dpi_), ui::Scale(28, dpi_),
        ui::Scale(16, dpi_), ui::Scale(16, dpi_));
    // 加宽预设下拉框，保证「原始（平坦）」等较长名称完整显示。
    MoveControl(equalizerPresetCombo_, ui::Scale(28, dpi_), ui::Scale(26, dpi_),
        ui::Scale(140, dpi_), ui::Scale(200, dpi_));
    MoveControl(equalizerResetButton_, ui::Scale(174, dpi_), ui::Scale(26, dpi_),
        ui::Scale(18, dpi_), ui::Scale(18, dpi_));
    const int sliderTop = ui::Scale(56, dpi_);
    const int sliderHeight = ui::Scale(78, dpi_);
    const int sliderWidth = ui::Scale(12, dpi_);
    for (int band = 0; band < MediaEnginePlayer::EqualizerBandCount; ++band) {
        const int left = band * static_cast<int>(client.right) / MediaEnginePlayer::EqualizerBandCount;
        const int right = (band + 1) * static_cast<int>(client.right) / MediaEnginePlayer::EqualizerBandCount;
        MoveControl(equalizerSliders_[static_cast<std::size_t>(band)],
            (left + right - sliderWidth) / 2, sliderTop, sliderWidth, sliderHeight);
    }
    InvalidateRect(equalizerWindow_, nullptr, FALSE);
}

void MainWindow::UpdateEqualizerControls() {
    if (equalizerWindow_ == nullptr) {
        return;
    }
    for (int band = 0; band < MediaEnginePlayer::EqualizerBandCount; ++band) {
        const float gain = std::clamp(settings_.equalizerGains[static_cast<std::size_t>(band)], -12.0f, 12.0f);
        SendMessageW(equalizerSliders_[static_cast<std::size_t>(band)], TBM_SETPOS, TRUE,
            static_cast<LPARAM>(std::lround(gain)));
    }
    int selectedPreset = 0;
    for (std::size_t index = 1; index < EqualizerPresets.size(); ++index) {
        if (settings_.equalizerGains == EqualizerPresets[index].gains) {
            selectedPreset = static_cast<int>(index);
            break;
        }
    }
    SendMessageW(equalizerPresetCombo_, CB_SETCURSEL, selectedPreset, 0);
    InvalidateRect(equalizerEnabledButton_, nullptr, FALSE);
    InvalidateRect(equalizerWindow_, nullptr, FALSE);
}

void MainWindow::UpdateEqualizerFromSlider(int band) {
    if (audio_ == nullptr || band < 0 || band >= MediaEnginePlayer::EqualizerBandCount) {
        return;
    }
    const int value = static_cast<int>(SendMessageW(equalizerSliders_[static_cast<std::size_t>(band)],
        TBM_GETPOS, 0, 0));
    const float gain = static_cast<float>(std::clamp(value, -12, 12));
    settings_.equalizerGains[static_cast<std::size_t>(band)] = gain;
    audio_->SetEqualizerGain(band, gain);
    SendMessageW(equalizerPresetCombo_, CB_SETCURSEL, 0, 0);
    InvalidateRect(equalizerWindow_, nullptr, FALSE);
}

void MainWindow::ApplyEqualizerPreset(int index) {
    if (audio_ == nullptr || index <= 0 || static_cast<std::size_t>(index) >= EqualizerPresets.size()) {
        return;
    }
    const EqualizerPreset& preset = EqualizerPresets[static_cast<std::size_t>(index)];
    settings_.equalizerGains = preset.gains;
    settings_.equalizerEnabled = index != 2;
    for (int band = 0; band < MediaEnginePlayer::EqualizerBandCount; ++band) {
        audio_->SetEqualizerGain(band, settings_.equalizerGains[static_cast<std::size_t>(band)]);
    }
    audio_->SetEqualizerEnabled(settings_.equalizerEnabled);
    UpdateEqualizerControls();
    InvalidateRect(equalizerEnabledButton_, nullptr, FALSE);
    InvalidateRect(equalizerWindow_, nullptr, FALSE);
    InvalidateRect(hwnd_, &bottomRect_, FALSE);
    SaveSettingsNow();
}

void MainWindow::UpdatePlaylistWindowTitle() {
    if (playlistWindow_ != nullptr) {
        const std::wstring name = currentPlaylistIndex_ >= 0 &&
            currentPlaylistIndex_ < static_cast<int>(settings_.playlists.size()) ?
            settings_.playlists[static_cast<std::size_t>(currentPlaylistIndex_)].name : L"播放列表";
        const std::wstring title = name + L" (" + std::to_wstring(playlist_.Tracks().size()) + L" 首)";
        SetWindowTextW(playlistWindow_, title.c_str());
        InvalidateRect(playlistWindow_, nullptr, FALSE);
    }
}

void MainWindow::SaveCurrentPlaylist() {
    settings_.playlist.clear();
    for (const AudioTrack& track : playlist_.Tracks()) {
        settings_.playlist.push_back(track.filePath);
    }
    settings_.currentTrackPath = playlist_.CurrentTrack() ? playlist_.CurrentTrack()->filePath : L"";
    if (settings_.playlists.empty()) {
        settings_.playlists.push_back(SavedPlaylist{ L"默认列表", {}, {} });
    }
    currentPlaylistIndex_ = std::clamp(currentPlaylistIndex_, 0,
        static_cast<int>(settings_.playlists.size()) - 1);
    SavedPlaylist& saved = settings_.playlists[static_cast<std::size_t>(currentPlaylistIndex_)];
    saved.tracks = settings_.playlist;
    saved.currentTrackPath = settings_.currentTrackPath;
    if (saved.name.empty()) {
        saved.name = currentPlaylistIndex_ == 0 ? L"默认列表" :
            L"新列表" + std::to_wstring(currentPlaylistIndex_ + 1);
    }
    settings_.currentPlaylistIndex = currentPlaylistIndex_;
}

void MainWindow::SwitchPlaylist(int index) {
    if (index < 0 || index >= static_cast<int>(settings_.playlists.size()) || index == currentPlaylistIndex_) {
        return;
    }
    const bool continuePlayback = audio_ && audio_->IsLoaded();
    std::wstring playingPath;
    if (continuePlayback) {
        const AudioTrack* playing = playbackQueue_.CurrentTrack();
        if (playing == nullptr) {
            playing = playlist_.CurrentTrack();
        }
        if (playing != nullptr) {
            playingPath = playing->filePath;
        }
    }
    if (currentPlaylistIndex_ >= 0 && currentPlaylistIndex_ < static_cast<int>(settings_.playlists.size())) {
        SaveCurrentPlaylist();
    }
    currentPlaylistIndex_ = index;
    settings_.currentPlaylistIndex = index;
    playlist_.Clear();
    const SavedPlaylist& saved = settings_.playlists[static_cast<std::size_t>(index)];
    playlist_.AddFiles(saved.tracks);
    UpdateTrackDurations();
    const AudioTrack* current = continuePlayback ? playlist_.FindByPath(playingPath) :
        playlist_.FindByPath(saved.currentTrackPath);
    if (current != nullptr) {
        playlist_.SetCurrentById(current->id);
    } else if (continuePlayback) {
        playlist_.SetCurrentById(0);
    } else {
        playlist_.SelectFirst();
    }
    if (!continuePlayback) {
        ResetPlaybackDisplay();
        LoadLyrics(playlist_.CurrentTrack());
        statusText_ = current ? L"待播放：" + current->DisplayName() : L"未播放";
    }
    RefreshPlaylist(true);
    UpdateTransportState();
}

void MainWindow::DeletePlaylist(int index) {
    if (index < 0 || index >= static_cast<int>(settings_.playlists.size())) {
        return;
    }
    SaveCurrentPlaylist();
    const bool deletingCurrent = index == currentPlaylistIndex_;
    settings_.playlists.erase(settings_.playlists.begin() + index);
    if (settings_.playlists.empty()) {
        settings_.playlists.push_back(SavedPlaylist{ L"默认列表", {}, {} });
    }
    if (index < currentPlaylistIndex_) {
        --currentPlaylistIndex_;
    }
    if (deletingCurrent) {
        const int next = std::min(index, static_cast<int>(settings_.playlists.size()) - 1);
        currentPlaylistIndex_ = -1;
        SwitchPlaylist(next);
    } else {
        settings_.currentPlaylistIndex = currentPlaylistIndex_;
        RefreshPlaylist();
        InvalidateRect(playlistWindow_, nullptr, FALSE);
    }
    UpdateTransportState();
}

void MainWindow::RenamePlaylist(int index) {
    if (index < 0 || index >= static_cast<int>(settings_.playlists.size())) {
        return;
    }
    std::wstring name = settings_.playlists[static_cast<std::size_t>(index)].name;
    const INT_PTR result = DialogBoxParamW(instance_, MAKEINTRESOURCEW(IDD_RENAME_PLAYLIST),
        playlistWindow_, RenamePlaylistDialogProc, reinterpret_cast<LPARAM>(&name));
    if (result != IDOK || name == settings_.playlists[static_cast<std::size_t>(index)].name) {
        return;
    }
    SaveCurrentPlaylist();
    settings_.playlists[static_cast<std::size_t>(index)].name = name;
    settingsStore_.Save(settings_);
    UpdatePlaylistWindowTitle();
    InvalidateRect(playlistWindow_, nullptr, FALSE);
    UpdateTransportState();
}

void MainWindow::CreatePlaylist() {
    if (settings_.playlists.size() >= 128) {
        MessageBoxW(playlistWindow_, L"最多可创建 128 个播放列表", AppTitle, MB_OK | MB_ICONWARNING);
        return;
    }
    SaveCurrentPlaylist();
    const int index = static_cast<int>(settings_.playlists.size());
    settings_.playlists.push_back(SavedPlaylist{ L"新列表" + std::to_wstring(index + 1), {}, {} });
    SwitchPlaylist(index);
}

void MainWindow::PaintPanel(HWND panel) {
    PAINTSTRUCT paint{};
    HDC target = BeginPaint(panel, &paint);
    RECT client{};
    GetClientRect(panel, &client);
    if (client.right <= 0 || client.bottom <= 0) {
        EndPaint(panel, &paint);
        return;
    }

    HDC dc = CreateCompatibleDC(target);
    HBITMAP bitmap = CreateCompatibleBitmap(target, client.right, client.bottom);
    const HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
    if (miniMode_ && panel == lyricsWindow_) {
        // 桌面歌词背景与边框跟随皮肤；歌词文字仍用用户自定义渐变色。
        const COLORREF deskBack = skin_.IsLoaded() ? skin_.CurrentPalette().background : PanelColor;
        const COLORREF deskBorder = skin_.IsLoaded() ? skin_.CurrentPalette().border : PanelBorderColor;
        ui::FillGradient(dc, client, deskBack, deskBack, true);
        HPEN borderPen = CreatePen(PS_SOLID, 1, deskBorder);
        const HGDIOBJ oldPen = SelectObject(dc, borderPen);
        const HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
        Rectangle(dc, 0, 0, client.right, client.bottom);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(borderPen);
        RECT line{ ui::Scale(8, dpi_), 0, client.right - ui::Scale(8, dpi_), client.bottom };
        ui::DrawGradientText(dc, currentLyric_, lyricFont_, line,
            settings_.lyricsColor, settings_.lyricsColor2, settings_.lyricsColor3,
            DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        BitBlt(target, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
        SelectObject(dc, oldBitmap);
        DeleteObject(bitmap);
        DeleteDC(dc);
        EndPaint(panel, &paint);
        return;
    }
    const wchar_t* panelSkin = panel == playlistWindow_ ? L"playlist_skin" :
        panel == equalizerWindow_ ? L"equalizer_skin" : L"lyric_skin";
    bool panelSkinPainted = false;
    if (skin_.IsLoaded()) {
        if (panel == playlistWindow_) {
            // 整块底色用皮肤背景色，避免右侧滚动条轨道区和列表底部露出纯黑。
            const COLORREF panelBack = skin_.CurrentPalette().background;
            ui::FillGradient(dc, client, panelBack, panelBack, true);
            RECT header{ 0, 0, client.right, ui::Scale(24, dpi_) };
            panelSkinPainted = skin_.DrawRegion(panelSkin, dc, header, RECT{ 0, 0, 270, 24 });
        } else if (panel == lyricsWindow_) {
            RECT header{ 0, 0, client.right, ui::Scale(24, dpi_) };
            RECT body{ 0, ui::Scale(24, dpi_), client.right, client.bottom };
            panelSkinPainted = skin_.DrawRegion(panelSkin, dc, header, RECT{ 0, 0, 270, 24 }) &&
                skin_.DrawRegion(panelSkin, dc, body, RECT{ 0, 24, 270, 56 });
        } else {
            panelSkinPainted = skin_.DrawBackground(panelSkin, dc, client);
        }
    }
    if (!panelSkinPainted) {
        ui::FillGradient(dc, client, PanelColor, PanelColor, true);
    }

    if (!skin_.IsLoaded()) {
        const int titleHeight = ui::Scale(20, dpi_);
        RECT titleBackground{ 0, 0, client.right, titleHeight };
        const HBRUSH titleBrush = CreateSolidBrush(PanelTitleColor);
        FillRect(dc, &titleBackground, titleBrush);
        DeleteObject(titleBrush);
        wchar_t title[128]{};
        GetWindowTextW(panel, title, _countof(title));
        if (panel == playlistWindow_) {
            RECT addButton{ 0, 0, ui::Scale(22, dpi_), titleHeight };
            ui::DrawText(dc, L"+", titleFont_, addButton, RGB(166, 218, 239),
                DT_CENTER | DT_SINGLELINE | DT_VCENTER);
            // 放大镜图标：点击展开/收起搜索框。
            const int cx = ui::Scale(33, dpi_);
            const int cy = titleHeight / 2;
            const int radius = ui::Scale(4, dpi_);
            const COLORREF iconColor = playlistSearchActive_ ? TitleIconColor : RGB(166, 218, 239);
            HPEN iconPen = CreatePen(PS_SOLID, std::max(1, ui::Scale(1, dpi_)), iconColor);
            const HGDIOBJ oldIconPen = SelectObject(dc, iconPen);
            const HGDIOBJ oldIconBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
            Ellipse(dc, cx - radius, cy - radius, cx + radius, cy + radius);
            MoveToEx(dc, cx + radius - ui::Scale(1, dpi_), cy + radius - ui::Scale(1, dpi_), nullptr);
            LineTo(dc, cx + radius + ui::Scale(2, dpi_), cy + radius + ui::Scale(2, dpi_));
            SelectObject(dc, oldIconBrush);
            SelectObject(dc, oldIconPen);
            DeleteObject(iconPen);
            // 歌曲信息开关：i 图标，点击切换悬停信息弹窗。
            const int infoCx = ui::Scale(56, dpi_);
            const int infoRadius = ui::Scale(5, dpi_);
            const COLORREF infoColor = settings_.trackInfoPopup ? TitleIconColor : RGB(166, 218, 239);
            HPEN infoPen = CreatePen(PS_SOLID, std::max(1, ui::Scale(1, dpi_)), infoColor);
            const HGDIOBJ oldInfoPen = SelectObject(dc, infoPen);
            const HGDIOBJ oldInfoBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
            Ellipse(dc, infoCx - infoRadius, cy - infoRadius, infoCx + infoRadius, cy + infoRadius);
            SelectObject(dc, oldInfoBrush);
            SelectObject(dc, oldInfoPen);
            DeleteObject(infoPen);
            RECT infoText{ infoCx - infoRadius, 0, infoCx + infoRadius, titleHeight };
            ui::DrawText(dc, L"i", boldFont_, infoText, infoColor,
                DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        }
        const int titleRight = client.right - ui::Scale(25, dpi_);
        RECT titleRect{ ui::Scale(panel == playlistWindow_ ? 70 : 8, dpi_), 0, titleRight, titleHeight };
        ui::DrawText(dc, title, boldFont_, titleRect, RGB(220, 239, 250),
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        RECT closeRect{ client.right - ui::Scale(22, dpi_), 0, client.right, titleHeight };
        ui::DrawText(dc, L"×", normalFont_, closeRect, RGB(166, 218, 239),
            DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    }

    if (skin_.IsLoaded()) {
        const SkinManager::Palette& palette = skin_.CurrentPalette();
        wchar_t title[128]{};
        GetWindowTextW(panel, title, _countof(title));
        const int titleHeight = ui::Scale(panel == playlistWindow_ ? 24 : 20, dpi_);
        const int titleLeft = ui::Scale(panel == playlistWindow_ ? 76 : 8, dpi_);
        const int titleRight = client.right - ui::Scale(
            panel == equalizerWindow_ ? 25 : 45, dpi_);
        RECT titleRect{ titleLeft, 0, titleRight, titleHeight };
        ui::DrawText(dc, title, boldFont_, titleRect, palette.text,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        if (panel == playlistWindow_) {
            // 标题栏工具按钮：新建列表(+)、搜索(放大镜)、歌曲信息(i)。
            // 点击区与 tooltip 区均为 x0-70 / y0-20，这里补齐对应绘制。
            const int buttonHeight = ui::Scale(20, dpi_);
            const int cy = buttonHeight / 2;
            const COLORREF idle = palette.muted;
            const COLORREF active = palette.accent;
            const int penWidth = std::max(1, ui::Scale(1, dpi_));

            RECT addRect{ 0, 0, ui::Scale(22, dpi_), buttonHeight };
            ui::DrawText(dc, L"+", titleFont_, addRect, idle,
                DT_CENTER | DT_SINGLELINE | DT_VCENTER);

            const int searchCx = ui::Scale(33, dpi_);
            const int searchRadius = ui::Scale(4, dpi_);
            const COLORREF searchColor = playlistSearchActive_ ? active : idle;
            HPEN searchPen = CreatePen(PS_SOLID, penWidth, searchColor);
            const HGDIOBJ oldSearchPen = SelectObject(dc, searchPen);
            const HGDIOBJ oldSearchBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
            Ellipse(dc, searchCx - searchRadius, cy - searchRadius,
                searchCx + searchRadius, cy + searchRadius);
            MoveToEx(dc, searchCx + searchRadius - ui::Scale(1, dpi_),
                cy + searchRadius - ui::Scale(1, dpi_), nullptr);
            LineTo(dc, searchCx + searchRadius + ui::Scale(2, dpi_),
                cy + searchRadius + ui::Scale(2, dpi_));
            SelectObject(dc, oldSearchBrush);
            SelectObject(dc, oldSearchPen);
            DeleteObject(searchPen);

            const int infoCx = ui::Scale(56, dpi_);
            const int infoRadius = ui::Scale(5, dpi_);
            const COLORREF infoColor = settings_.trackInfoPopup ? active : idle;
            HPEN infoPen = CreatePen(PS_SOLID, penWidth, infoColor);
            const HGDIOBJ oldInfoPen = SelectObject(dc, infoPen);
            const HGDIOBJ oldInfoBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
            Ellipse(dc, infoCx - infoRadius, cy - infoRadius,
                infoCx + infoRadius, cy + infoRadius);
            SelectObject(dc, oldInfoBrush);
            SelectObject(dc, oldInfoPen);
            DeleteObject(infoPen);
            RECT infoText{ infoCx - infoRadius, 0, infoCx + infoRadius, buttonHeight };
            ui::DrawText(dc, L"i", boldFont_, infoText, infoColor,
                DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        }
        // 均衡器的关闭图标统一用下面的皮肤图片 exit 绘制，避免文字 × 与图片重复出现两个 X。
    }

    if (skin_.IsLoaded()) {
        const bool topmost = (GetWindowLongPtrW(panel, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        if (panel == lyricsWindow_ || panel == playlistWindow_) {
            RECT pin{ client.right - ui::Scale(27, dpi_), ui::Scale(4, dpi_),
                client.right - ui::Scale(10, dpi_), ui::Scale(23, dpi_) };
            skin_.DrawFrame(L"ontop", dc, pin, topmost ? 2 : 0);
        }
        // 搜索框使用独立的弹出对话框，这里不再常驻绘制 playlist_toolbar 背景条。
        if (panel == equalizerWindow_) {
            RECT close{ client.right - ui::Scale(22, dpi_), ui::Scale(4, dpi_),
                client.right - ui::Scale(5, dpi_), ui::Scale(23, dpi_) };
            skin_.DrawFrame(L"exit", dc, close, 0);
        }
    }

    if (panel == playlistWindow_) {
        DrawPlaylistHeader(dc, client);
    }

    if (panel == lyricsWindow_) {
        // 编辑模式下在标题栏下方绘制工具栏按钮。
        if (lyricsEditor_ != nullptr) {
            RECT toolbar{ 0, static_cast<int>(ui::Scale(20, dpi_)), client.right,
                static_cast<int>(ui::Scale(42, dpi_)) };
            const HBRUSH toolbarBrush = CreateSolidBrush(
                skin_.IsLoaded() ? skin_.CurrentPalette().background : PanelTitleColor);
            FillRect(dc, &toolbar, toolbarBrush);
            DeleteObject(toolbarBrush);
            const bool playing = audio_ && audio_->IsPlaying();
            const wchar_t* labels[] = { L"返回", L"保存", L"插入时间", L"◀◀",
                playing ? L"‖" : L"▶", L"▶▶" };
            const auto buttons = LyricsEditorButtonRects();
            for (int index = 0; index < 6; ++index) {
                ui::DrawText(dc, labels[index], normalFont_, buttons[static_cast<std::size_t>(index)],
                    skin_.IsLoaded() ? skin_.CurrentPalette().muted : RGB(166, 218, 239),
                    DT_CENTER | DT_SINGLELINE | DT_VCENTER);
            }
        }
        const COLORREF lyricSide = skin_.IsLoaded()
            ? skin_.CurrentPalette().accentDim : RGB(115, 157, 181);
        const int top = ui::Scale(lyricsEditor_ != nullptr ? 42 :
            (skin_.IsLoaded() ? 29 : 24), dpi_);
        const int bottom = client.bottom - ui::Scale(4, dpi_);
        // 行高随面板歌词字号一起缩放（默认 16 号时仍为 36），放大/缩小时间距都一致。
        const int rowHeight = ui::Scale(std::clamp(settings_.panelLyricsFontSize, 12, 28) + 20 +
            std::clamp(settings_.lyricsLineSpacing, 0, 16), dpi_);
        const int rowCount = std::max(1, (bottom - top) / rowHeight);
        const int currentRow = rowCount / 2;
        const int gridTop = top + std::max(0, (bottom - top - rowCount * rowHeight) / 2);
        const int centerIndex = std::max(0, lastLyricIndex_);
        const UINT textFormat = DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS;
        for (int row = 0; row < rowCount; ++row) {
            const bool current = row == currentRow;
            const std::wstring* text = nullptr;
            if (lyrics_.empty()) {
                if (current) {
                    text = &currentLyric_;
                } else if (row + 1 == currentRow) {
                    text = &previousLyric_;
                } else if (row == currentRow + 1) {
                    text = &nextLyric_;
                }
            } else {
                const int lineIndex = centerIndex + row - currentRow;
                if (lineIndex >= 0 && static_cast<std::size_t>(lineIndex) < lyrics_.size()) {
                    text = &lyrics_[static_cast<std::size_t>(lineIndex)].text;
                }
            }
            if (text == nullptr || text->empty()) {
                continue;
            }
            const int rowTop = gridTop + row * rowHeight;
            RECT line{ ui::Scale(18, dpi_), rowTop,
                client.right - ui::Scale(18, dpi_), rowTop + rowHeight };
            if (current) {
                bool karaokeDrawn = false;
                if (settings_.lyricsKaraoke && !lyrics_.empty()) {
                    // 卡拉OK模式：按当前行到下一行的时间进度从左向右扫光。
                    const std::size_t index = static_cast<std::size_t>(std::clamp(centerIndex, 0,
                        static_cast<int>(lyrics_.size()) - 1));
                    const double start = lyrics_[index].timeSeconds;
                    double end = index + 1 < lyrics_.size() ?
                        lyrics_[index + 1].timeSeconds : start + 5.0;
                    if (end - start < 0.1) {
                        end = start + 5.0;
                    }
                    const double progress = std::clamp(
                        (positionSeconds_ - start) / (end - start), 0.0, 1.0);
                    // 未唱部分也走同一套抗锯齿渐变绘制（仅压暗颜色），
                    // 与扫光部分笔画完全重合，避免出现灰色文字阴影。
                    const auto dim = [](COLORREF color) {
                        return RGB(GetRValue(color) * 70 / 100,
                            GetGValue(color) * 70 / 100,
                            GetBValue(color) * 70 / 100);
                    };
                    ui::DrawGradientText(dc, *text, lyricFont_, line,
                        dim(settings_.lyricsColor), dim(settings_.lyricsColor2),
                        dim(settings_.lyricsColor3), textFormat);
                    if (progress > 0.0) {
                        // 扫光按文字实际宽度推进；文字居中，需从文字左边缘开始。
                        SIZE lyricExtent{};
                        const HGDIOBJ oldLyricFont = SelectObject(dc, lyricFont_);
                        GetTextExtentPoint32W(dc, text->c_str(),
                            static_cast<int>(text->size()), &lyricExtent);
                        SelectObject(dc, oldLyricFont);
                        const int textWidth = (std::min)(static_cast<int>(lyricExtent.cx),
                            static_cast<int>(line.right - line.left));
                        const int textLeft = line.left +
                            (line.right - line.left - textWidth) / 2;
                        const int sweepRight = textLeft +
                            static_cast<int>(static_cast<double>(textWidth) * progress);
                        IntersectClipRect(dc, textLeft, line.top, sweepRight, line.bottom);
                        ui::DrawGradientText(dc, *text, lyricFont_, line,
                            settings_.lyricsColor, settings_.lyricsColor2, settings_.lyricsColor3,
                            textFormat);
                        SelectClipRgn(dc, nullptr);
                    }
                    karaokeDrawn = true;
                }
                if (!karaokeDrawn) {
                    ui::DrawGradientText(dc, *text, lyricFont_, line,
                        settings_.lyricsColor, settings_.lyricsColor2, settings_.lyricsColor3,
                        textFormat);
                }
            } else {
                // 其他歌词不再统一小号：按与当前行的距离按比例缩小。
                const int distance = std::abs(row - currentRow);
                HFONT sideFont = distance <= 1 ? lyricSideFont_ : lyricSideFarFont_;
                ui::DrawText(dc, *text, sideFont, line, lyricSide, textFormat);
            }
        }
    } else if (panel == equalizerWindow_) {
        // 皮肤模式下均衡器所有线条与文字都从当前皮肤派生，换肤时同步变色。
        const bool themed = skin_.IsLoaded();
        const SkinManager::Palette& palette = skin_.CurrentPalette();
        const COLORREF gridColor = themed ? ShadeColor(palette.background, 0.45)
            : RGB(31, 68, 95);
        const COLORREF zeroColor = themed ? palette.accentDim : RGB(48, 104, 139);
        const COLORREF labelColor = themed ? palette.muted : RGB(126, 199, 230);
        const COLORREF gainColor = themed ? palette.accent : RGB(102, 220, 255);
        RECT range{ client.right - ui::Scale(130, dpi_), ui::Scale(26, dpi_),
            client.right - ui::Scale(10, dpi_), ui::Scale(44, dpi_) };
        ui::DrawText(dc, L"±12 dB", monoFont_, range, labelColor,
            DT_RIGHT | DT_SINGLELINE | DT_VCENTER);

        const int sliderTop = ui::Scale(56, dpi_);
        const int sliderBottom = ui::Scale(134, dpi_);
        HPEN gridPen = CreatePen(PS_SOLID, 1, gridColor);
        const HGDIOBJ oldPen = SelectObject(dc, gridPen);
        MoveToEx(dc, ui::Scale(8, dpi_), ui::Scale(52, dpi_), nullptr);
        LineTo(dc, client.right - ui::Scale(8, dpi_), ui::Scale(52, dpi_));
        for (int band = 1; band < MediaEnginePlayer::EqualizerBandCount; ++band) {
            const int x = band * client.right / MediaEnginePlayer::EqualizerBandCount;
            MoveToEx(dc, x, sliderTop, nullptr);
            LineTo(dc, x, sliderBottom);
        }
        SelectObject(dc, oldPen);
        DeleteObject(gridPen);
        HPEN zeroPen = CreatePen(PS_SOLID, 1, zeroColor);
        const HGDIOBJ oldZeroPen = SelectObject(dc, zeroPen);
        MoveToEx(dc, ui::Scale(8, dpi_), (sliderTop + sliderBottom) / 2, nullptr);
        LineTo(dc, client.right - ui::Scale(8, dpi_), (sliderTop + sliderBottom) / 2);
        SelectObject(dc, oldZeroPen);
        DeleteObject(zeroPen);

        for (int band = 0; band < MediaEnginePlayer::EqualizerBandCount; ++band) {
            const int left = band * client.right / MediaEnginePlayer::EqualizerBandCount;
            const int right = (band + 1) * client.right / MediaEnginePlayer::EqualizerBandCount;
            wchar_t gainText[32];
            swprintf_s(gainText, L"%+.0f",
                static_cast<double>(settings_.equalizerGains[static_cast<std::size_t>(band)]));
            RECT gain{ left, ui::Scale(140, dpi_), right, ui::Scale(158, dpi_) };
            ui::DrawText(dc, gainText, monoFont_, gain, gainColor,
                DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        }
    } else if (panel == playlistWindow_) {
        // 左侧播放列表栏 + 右侧滚动条：皮肤与非皮肤模式都显示。
        const bool themed = skin_.IsLoaded();
        const SkinManager::Palette& palette = skin_.CurrentPalette();
        const int sidebarWidth = ui::Scale(64, dpi_);
        const int rowHeight = ui::Scale(22, dpi_);
        const int titleHeight = ui::Scale(themed ? 24 : 20, dpi_);
        if (themed) {
            // 皮肤只绘制了顶部标题图，列表区底色需显式填充侧边栏，避免透出系统黑底。
            RECT sidebar{ 0, titleHeight, sidebarWidth, client.bottom };
            const HBRUSH sidebarBrush = CreateSolidBrush(palette.background);
            FillRect(dc, &sidebar, sidebarBrush);
            DeleteObject(sidebarBrush);
        }
        for (std::size_t index = 0; index < settings_.playlists.size(); ++index) {
            RECT row{ 1, titleHeight + static_cast<int>(index) * rowHeight,
                sidebarWidth - 1, titleHeight + (static_cast<int>(index) + 1) * rowHeight };
            if (row.top >= client.bottom - 1) {
                break;
            }
            const bool active = static_cast<int>(index) == currentPlaylistIndex_;
            if (active) {
                const HBRUSH activeBrush = CreateSolidBrush(
                    themed ? palette.accentDim : RGB(30, 113, 178));
                FillRect(dc, &row, activeBrush);
                DeleteObject(activeBrush);
            }
            RECT name = row;
            name.left += ui::Scale(5, dpi_);
            name.right -= ui::Scale(3, dpi_);
            ui::DrawText(dc, settings_.playlists[index].name, normalFont_, name,
                active ? palette.text : (themed ? palette.muted : RGB(166, 218, 239)),
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        }
        HPEN dividerPen = CreatePen(PS_SOLID, 1, themed ? palette.border : PanelBorderColor);
        const HGDIOBJ oldDividerPen = SelectObject(dc, dividerPen);
        MoveToEx(dc, sidebarWidth - 1, titleHeight, nullptr);
        LineTo(dc, sidebarWidth - 1, client.bottom - 1);
        SelectObject(dc, oldDividerPen);
        DeleteObject(dividerPen);

        playlistPaintedTop_ = static_cast<int>(SendMessageW(playlistBox_, LB_GETTOPINDEX, 0, 0));
        RECT thumb = PlaylistScrollThumb();
        if (thumb.bottom > thumb.top) {
            // 皮肤模式保留 1px 内缩；经典模式让滑块填满轨道并贴到右侧边框。
            if (themed) {
                InflateRect(&thumb, -ui::Scale(1, dpi_), 0);
            }
            const HBRUSH thumbBrush = CreateSolidBrush(
                themed ? palette.accent : RGB(44, 145, 200));
            FillRect(dc, &thumb, thumbBrush);
            DeleteObject(thumbBrush);
        }
    }

    if (!skin_.IsLoaded()) {
        HPEN borderPen = CreatePen(PS_SOLID, 1, PanelBorderColor);
        const HGDIOBJ oldBorderPen = SelectObject(dc, borderPen);
        const HGDIOBJ oldBorderBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
        Rectangle(dc, 0, 0, client.right, client.bottom);
        if (panel == playlistWindow_) {
            MoveToEx(dc, 0, client.bottom - 1, nullptr);
            LineTo(dc, client.right, client.bottom - 1);
        }
        SelectObject(dc, oldBorderBrush);
        SelectObject(dc, oldBorderPen);
        DeleteObject(borderPen);
    }

    BitBlt(target, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(panel, &paint);
}

LRESULT MainWindow::HandleMessage(UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE:
        return CreateControls() ? 0 : -1;

    case WmAppUpdateAvailable: {
        if (updatePromptShown_ || closing_ || !updateChecker_) {
            return 0;
        }
        const UpdateChecker::Result versions = updateChecker_->GetResult();
        if (versions.current.empty() || versions.latest.empty()) {
            return 0;
        }
        updatePromptShown_ = true;
        const bool download = UpdatePromptWindow::ShowModal(hwnd_, versions);
        if (download) {
            ShellExecuteW(hwnd_, L"open", L"https://www.zsfks.top/player.php",
                nullptr, nullptr, SW_SHOWNORMAL);
        }
        return 0;
    }

    case WmAppRestorePlaylistScroll:
        SetPlaylistTopIndex(static_cast<int>(wParam));
        return 0;

    case WmAppMetadataReady: {
        bool changed = false;
        bool currentMetadataReady = false;
        if (metadataWorker_) {
            const std::vector<MetadataWorker::Result> results = metadataWorker_->DrainResults();
            for (const MetadataWorker::Result& result : results) {
                // 即使已经切到其他列表也保留缓存；只对当前列表按路径重新定位曲目。
                metadataCache_[result.path] = result.metadata;
                const AudioTrack* track = playlist_.FindByPath(result.path);
                if (track != nullptr && !track->metadataLoaded) {
                    const bool needsOnlineLyrics = track->id == playlist_.CurrentId() && lyrics_.empty();
                    const MediaMetadata& metadata = result.metadata;
                    changed = playlist_.SetTrackMetadata(track->id, metadata.title, metadata.artist,
                        metadata.album, metadata.durationSeconds) || changed;
                    currentMetadataReady = currentMetadataReady || needsOnlineLyrics;
                }
            }
        }
        if (changed && playlistBox_ != nullptr) {
            // 不重建列表，保留用户当前选择和滚动位置。
            InvalidateRect(playlistBox_, nullptr, FALSE);
        }
        if (currentMetadataReady) {
            if (const AudioTrack* current = playlist_.CurrentTrack()) {
                RequestOnlineLyrics(*current);
            }
        }
        return 0;
    }

    case WmAppOnlineLyricsReady: {
        if (!onlineLyricsWorker_ || closing_) {
            return 0;
        }
        std::vector<OnlineLyricsWorker::Result> results = onlineLyricsWorker_->DrainResults();
        const AudioTrack* current = playlist_.CurrentTrack();
        if (current == nullptr || lyricsEditor_ != nullptr) {
            return 0;
        }
        for (OnlineLyricsWorker::Result& result : results) {
            if (result.trackId != current->id || result.filePath != current->filePath) {
                continue;
            }
            if (result.lines.empty()) {
                // 手动选择后该曲没有歌词：自动尝试列表中的下一首。
                if (result.manual) {
                    TryNextLyricsCandidate();
                }
                continue;
            }
            // 手动选择可以覆盖当前歌词；自动匹配只填补空歌词。
            if (!result.manual && !lyrics_.empty()) {
                continue;
            }
            lyrics_ = std::move(result.lines);
            lastLyricIndex_ = -2;
            UpdateLyrics(positionSeconds_);
            AutoFitLyricsPanel();
            if (result.manual) {
                CloseLyricsSearchDialog();
            }
        }
        return 0;
    }

    case WmAppOnlineLyricsSearch: {
        if (!onlineLyricsWorker_ || closing_) {
            return 0;
        }
        const std::vector<OnlineLyricsSearchResult> results =
            onlineLyricsWorker_->DrainSearchResults();
        if (lyricsSearchDialog_ == nullptr || !IsWindow(lyricsSearchDialog_)) {
            return 0;
        }
        for (const OnlineLyricsSearchResult& result : results) {
            // 丢弃过期关键字的迟到结果。
            if (result.query != lyricsSearchQuery_) {
                continue;
            }
            // 按与当前歌曲的匹配度排序，最匹配的版本排在最前并默认选中。
            const AudioTrack* current = playlist_.CurrentTrack();
            const std::wstring localTitle = current != nullptr ? current->title : std::wstring();
            const std::wstring localArtist = current != nullptr ? current->artist : std::wstring();
            const double localDuration = current != nullptr ? current->durationSeconds : 0.0;
            lyricsSearchCandidates_ = result.items;
            // 只保留歌名相近的候选：同歌手的其它歌曲、风格相近的翻唱不再混入列表。
            const std::wstring localTitleKey = LyricsTitleKey(localTitle);
            if (!localTitleKey.empty()) {
                lyricsSearchCandidates_.erase(std::remove_if(lyricsSearchCandidates_.begin(),
                    lyricsSearchCandidates_.end(),
                    [&localTitleKey](const OnlineLyricsCandidate& candidate) {
                        return !LyricsTitlesRelated(localTitleKey,
                            LyricsTitleKey(candidate.title));
                    }), lyricsSearchCandidates_.end());
            }
            std::vector<int> scores(lyricsSearchCandidates_.size(), 0);
            for (std::size_t index = 0; index < lyricsSearchCandidates_.size(); ++index) {
                scores[index] = LyricsCandidateScore(lyricsSearchCandidates_[index], localTitle,
                    localArtist, localDuration);
            }
            std::vector<std::size_t> order(lyricsSearchCandidates_.size());
            std::iota(order.begin(), order.end(), std::size_t{ 0 });
            std::stable_sort(order.begin(), order.end(), [&scores](std::size_t left, std::size_t right) {
                return scores[left] > scores[right];
            });
            std::vector<OnlineLyricsCandidate> sorted;
            sorted.reserve(lyricsSearchCandidates_.size());
            for (std::size_t index : order) {
                sorted.push_back(std::move(lyricsSearchCandidates_[index]));
            }
            lyricsSearchCandidates_ = std::move(sorted);

            if (lyricsSearchList_ != nullptr) {
                SendMessageW(lyricsSearchList_, LB_RESETCONTENT, 0, 0);
                for (const OnlineLyricsCandidate& candidate : lyricsSearchCandidates_) {
                    std::wstring text = candidate.title;
                    if (!candidate.artist.empty()) {
                        text += L" - " + candidate.artist;
                    }
                    if (candidate.durationSeconds > 0.0) {
                        text += L"  [" + ui::FormatTime(candidate.durationSeconds) + L"]";
                    }
                    SendMessageW(lyricsSearchList_, LB_ADDSTRING, 0,
                        reinterpret_cast<LPARAM>(text.c_str()));
                }
                if (!lyricsSearchCandidates_.empty()) {
                    SendMessageW(lyricsSearchList_, LB_SETCURSEL, 0, 0);
                }
            }
            if (lyricsSearchCandidates_.empty()) {
                SetDlgItemTextW(lyricsSearchDialog_, IDC_LYRICS_SEARCH_STATUS,
                    L"未找到歌名相近的结果，请换个关键字");
            } else {
                const OnlineLyricsCandidate& best = lyricsSearchCandidates_.front();
                std::wstring status = L"找到 " +
                    std::to_wstring(lyricsSearchCandidates_.size()) + L" 首，已选中匹配度最高：";
                status += best.title;
                if (!best.artist.empty()) {
                    status += L" - " + best.artist;
                }
                SetDlgItemTextW(lyricsSearchDialog_, IDC_LYRICS_SEARCH_STATUS, status.c_str());
            }
        }
        return 0;
    }

    case WmAppMediaLibraryChanged:
        lockking::RefreshSettingsDialogMediaCount(settingsDialog_);
        // 媒体库目录内文件变化时，自动同步默认播放列表。
        SyncMediaLibraryToPlaylist();
        return 0;

    case WmAppApplyMediaLibrary:
        // 延迟到消息循环中重建监听，避免设置页勾选时同步阻塞界面。
        mediaLibrary_.SetFolders(settings_.mediaLibraryFolders, settings_.mediaLibraryAutoUpdate,
            [this] { PostMessageW(hwnd_, WmAppMediaLibraryChanged, 0, 0); });
        return 0;

    case WmAppClearFocus: {
        // 搜索浮层打开时保持输入焦点，避免点击放大镜后焦点被抢走而无法输入。
        HWND focus = GetFocus();
        if (playlistSearchActive_ && searchDialog_ != nullptr && IsWindow(searchDialog_) &&
            focus != nullptr && IsChild(searchDialog_, focus)) {
            return 0;
        }
        HWND target = reinterpret_cast<HWND>(lParam);
        // 歌词编辑模式下焦点始终留在编辑框，点击工具栏按钮后也能继续输入。
        if (lyricsEditor_ != nullptr && IsWindow(lyricsEditor_) &&
            (target == nullptr || target == lyricsWindow_ || target == lyricsEditor_)) {
            SetFocus(lyricsEditor_);
            return 0;
        }
        SetFocus(target != nullptr && IsWindow(target) ? target : hwnd_);
        return 0;
    }

    case WmAppTrayIcon:
        if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
            if (minimizedToTray_) {
                RestoreFromTray();
            } else if (miniMode_) {
                ToggleMiniMode();
            }
        } else if (lParam == WM_RBUTTONUP) {
            POINT screenPoint{};
            GetCursorPos(&screenPoint);
            ShowLogoMenu(&screenPoint);
        }
        return 0;

    case WM_NCPAINT:
        return 0;

    case WM_NCCALCSIZE:
        if (wParam == TRUE) {
            return 0;
        }
        break;

    case WM_NCRBUTTONUP:
        // 迷你模式窗口主体按标题栏拖动，右键不会产生 WM_CONTEXTMENU；此处弹出主菜单。
        if (miniMode_ && wParam == HTCAPTION) {
            POINT screen{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            ShowLogoMenu(&screen);
            return 0;
        }
        break;

    case WM_NCHITTEST: {
        const POINT screen{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        POINT point = screen;
        ScreenToClient(hwnd_, &point);
        if (icon_ != nullptr) {
            const int iconX = skin_.IsLoaded() ? (miniMode_ ? 2 : 6) : (miniMode_ ? 3 : 8);
            RECT iconRect{ titleRect_.left + ui::Scale(iconX, dpi_), titleRect_.top + ui::Scale(4, dpi_),
                titleRect_.left + ui::Scale(iconX + 16, dpi_), titleRect_.top + ui::Scale(20, dpi_) };
            if (PtInRect(&iconRect, point)) {
                return HTCLIENT;
            }
        }
        if (PtInRect(&minimizeIconRect_, point) || PtInRect(&closeIconRect_, point)) {
            return HTCLIENT;
        }
        // 迷你频谱需要接收客户端点击，不能按标题栏拖动处理。
        if (miniMode_) {
            const RECT visualRect{ ui::Scale(133, dpi_), ui::Scale(2, dpi_),
                ui::Scale(173, dpi_), ui::Scale(23, dpi_) };
            if (PtInRect(&visualRect, point)) {
                return HTCLIENT;
            }
        }
        if (PtInRect(&titleRect_, point)) {
            HWND child = WindowFromPoint(screen);
            if (child != nullptr && child != hwnd_) {
                return HTCLIENT;
            }
            return HTCAPTION;
        }
        return HTCLIENT;
    }

    case WM_MOUSEMOVE:
        // 主窗口上的最小化/关闭图标使用跟踪式提示，在这里跟踪鼠标停留。
        UpdateTitleTooltip({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) });
        break;

    case WM_MOUSELEAVE:
        titleTipTracking_ = false;
        HideTitleTooltip();
        break;

    case WM_LBUTTONDOWN: {
        POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        HideTitleTooltip();
        if (icon_ != nullptr) {
            const int iconX = skin_.IsLoaded() ? (miniMode_ ? 2 : 6) : (miniMode_ ? 3 : 8);
            RECT iconRect{ titleRect_.left + ui::Scale(iconX, dpi_), titleRect_.top + ui::Scale(4, dpi_),
                titleRect_.left + ui::Scale(iconX + 16, dpi_), titleRect_.top + ui::Scale(20, dpi_) };
            if (PtInRect(&iconRect, point)) {
                ShowLogoMenu();
                return 0;
            }
        }
        // 点击视觉区域循环切换：梦幻星空 / 频谱分析 / 示波显示。
        const RECT visualRect = miniMode_
            ? RECT{ ui::Scale(133, dpi_), ui::Scale(2, dpi_), ui::Scale(173, dpi_), ui::Scale(23, dpi_) }
            : screenRect_;
        if (visualRect.right > visualRect.left && PtInRect(&visualRect, point)) {
            visualMode_ = (visualMode_ + 1) % 3;
            InvalidateRect(hwnd_, &visualRect, FALSE);
            return 0;
        }
        break;
    }

    case WM_LBUTTONUP: {
        const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        if (PtInRect(&minimizeIconRect_, point)) {
            MinimizeToTray();
            return 0;
        }
        if (PtInRect(&closeIconRect_, point)) {
            SendMessageW(hwnd_, WM_CLOSE, 0, 0);
            return 0;
        }
        break;
    }

    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        int logicalWidth = 0;
        int logicalHeight = 0;
        SkinWindowSize(logicalWidth, logicalHeight);
        info->ptMinTrackSize.x = ui::Scale(logicalWidth, dpi_);
        info->ptMinTrackSize.y = ui::Scale(logicalHeight, dpi_);
        info->ptMaxTrackSize = info->ptMinTrackSize;
        return 0;
    }

    case WM_DPICHANGED: {
        dpi_ = HIWORD(wParam);
        RecreateFonts();
        SendMessageW(playlistBox_, LB_SETITEMHEIGHT, 0, ui::Scale(30, dpi_));
        const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top,
            Width(*suggested), Height(*suggested), SWP_NOZORDER | SWP_NOACTIVATE);
        Layout();
        UpdatePlaylistAddTooltipRect();
        return 0;
    }

    case WM_MOVING:
        MoveAttachedPanels(reinterpret_cast<const RECT*>(lParam));
        return 0;

    case WM_MOVE:
        MoveAttachedPanels();
        return 0;

    case WM_SIZE:
        Layout();
        return 0;

    case WM_SYSCOMMAND: {
        const UINT command = static_cast<UINT>(wParam & 0xFFF0);
        if (command == SC_MAXIMIZE || command == SC_SIZE) {
            return 0;
        }
        if (command == SC_MINIMIZE) {
            MinimizeToTray();
            return 0;
        }
        break;
    }

    case WM_CTLCOLORLISTBOX:
        if (reinterpret_cast<HWND>(lParam) == playlistBox_) {
            HDC controlDc = reinterpret_cast<HDC>(wParam);
            const SkinManager::Palette& palette = skin_.CurrentPalette();
            SetBkColor(controlDc, skin_.IsLoaded() ? palette.background : PanelColor);
            SetTextColor(controlDc, skin_.IsLoaded() ? palette.muted : RGB(166, 218, 239));
            SetDCBrushColor(controlDc, skin_.IsLoaded() ? palette.background : PanelColor);
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        break;

    case WM_CTLCOLOREDIT:
        if (reinterpret_cast<HWND>(lParam) == lyricsEditor_) {
            HDC controlDc = reinterpret_cast<HDC>(wParam);
            const SkinManager::Palette& palette = skin_.CurrentPalette();
            SetBkColor(controlDc, skin_.IsLoaded() ? palette.background : PanelColor);
            SetTextColor(controlDc, skin_.IsLoaded() ? palette.text : RGB(220, 239, 250));
            SetDCBrushColor(controlDc, skin_.IsLoaded() ? palette.background : PanelColor);
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        break;

    case WM_CTLCOLORSTATIC: {
        const HWND control = reinterpret_cast<HWND>(lParam);
        const int controlId = control != nullptr ? GetDlgCtrlID(control) : 0;
        const bool equalizerSlider = controlId >= IDC_EQUALIZER_SLIDER_BASE &&
            controlId < IDC_EQUALIZER_SLIDER_BASE + MediaEnginePlayer::EqualizerBandCount;
        if (control == seekSlider_ || control == volumeSlider_ || equalizerSlider) {
            HDC controlDc = reinterpret_cast<HDC>(wParam);
            SetBkMode(controlDc, TRANSPARENT);
            SetDCBrushColor(controlDc, skin_.IsLoaded() ? skin_.CurrentPalette().text :
                equalizerSlider ? PanelColor : ChromeColor);
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
    }
        break;

    case ui::WmSliderBackground:
        return PaintSliderBackground(hwnd_, reinterpret_cast<HDC>(wParam),
            reinterpret_cast<HWND>(lParam)) ? TRUE : FALSE;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        Paint();
        return 0;

    case WM_DRAWITEM: {
        const auto* item = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
        if (item->CtlType == ODT_LISTBOX && item->CtlID == IDC_PLAYLIST) {
            DrawListItem(*item);
            return TRUE;
        }
        if (item->CtlType == ODT_BUTTON) {
            DrawButton(*item);
            return TRUE;
        }
        break;
    }

    case WM_MEASUREITEM: {
        auto* item = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
        if (item->CtlType == ODT_LISTBOX) {
            item->itemHeight = ui::Scale(30, dpi_);
            return TRUE;
        }
        break;
    }

    case WM_COMMAND: {
        const int id = LOWORD(wParam);
        const int notification = HIWORD(wParam);
        if (id >= IDM_PLAYLIST_SELECT_BASE &&
            id < IDM_PLAYLIST_SELECT_BASE + static_cast<int>(settings_.playlists.size())) {
            SwitchPlaylist(id - IDM_PLAYLIST_SELECT_BASE);
            return 0;
        }
        if (id == IDC_EQUALIZER_PRESET) {
            if (notification == CBN_SELCHANGE) {
                ApplyEqualizerPreset(static_cast<int>(SendMessageW(equalizerPresetCombo_, CB_GETCURSEL, 0, 0)));
            }
            return 0;
        }
        if (id == IDC_MODE_COMBO) {
            if (notification == CBN_SELCHANGE) {
                const int selected = static_cast<int>(SendMessageW(modeCombo_, CB_GETCURSEL, 0, 0));
                if (selected >= 0 && selected <= 3) {
                    settings_.playbackMode = static_cast<PlaybackMode>(selected);
                    InvalidateRect(hwnd_, &bottomRect_, FALSE);
                    SaveSettingsNow();
                }
            }
            return 0;
        }
        if (id == IDC_PLAYLIST) {
            if (notification == LBN_DBLCLK) {
                ExecutePlaylistCommand(IDM_PLAY_SELECTED);
            } else if (notification == LBN_SELCHANGE) {
                EnableWindow(removeButton_, !SelectedIds().empty());
            }
            return 0;
        }
        if (notification == BN_CLICKED) {
            switch (id) {
            case IDC_PIN_BUTTON:
                settings_.alwaysOnTop = !settings_.alwaysOnTop;
                ApplyTopmost();
                UpdateTransportState();
                SaveSettingsNow();
                return 0;
            case IDC_LOGO_BUTTON:
                return 0;
            case IDC_MINI_BUTTON:
                ToggleMiniMode();
                return 0;
            case IDC_MINIMIZE_BUTTON:
                MinimizeToTray();
                return 0;
            case IDC_CLOSE_BUTTON:
                SendMessageW(hwnd_, WM_CLOSE, 0, 0);
                return 0;
            case IDC_ADD_FILES_BUTTON: AddFilesDialog(); return 0;
            case IDC_ADD_FOLDER_BUTTON: AddFolderDialog(); return 0;
            case IDM_NEW_PLAYLIST: CreatePlaylist(); return 0;
            case IDM_ASSOCIATE_MEDIA: AssociateMediaFiles(); return 0;
            case IDM_ABOUT_PLAYER:
                DialogBoxParamW(instance_, MAKEINTRESOURCEW(IDD_ABOUT_PLAYER), hwnd_, AboutDialogProc, 0);
                return 0;
            case IDC_REMOVE_BUTTON: RemoveSelected(); return 0;
            case IDC_CLEAR_BUTTON: ClearPlaylist(); return 0;
            case IDC_LYRICS_BUTTON: TogglePanel(PanelKind::Lyrics); return 0;
            case IDC_LIST_BUTTON: TogglePanel(PanelKind::Playlist); return 0;
            case IDC_EQUALIZER_BUTTON: TogglePanel(PanelKind::Equalizer); return 0;
            case IDC_PREVIOUS_BUTTON: PlayPrevious(); return 0;
            case IDC_PLAY_BUTTON: TogglePlayback(); return 0;
            case IDC_STOP_BUTTON: StopPlayback(); return 0;
            case IDC_NEXT_BUTTON: PlayNext(); return 0;
            case IDC_MUTE_BUTTON:
                settings_.isMuted = !settings_.isMuted;
                audio_->SetMuted(settings_.isMuted);
                UpdateTransportState();
                SaveSettingsNow();
                return 0;
            case IDC_EQUALIZER_RESET:
                ApplyEqualizerPreset(2);
                return 0;
            case IDC_EQUALIZER_ENABLED:
                settings_.equalizerEnabled = !settings_.equalizerEnabled;
                audio_->SetEqualizerEnabled(settings_.equalizerEnabled);
                InvalidateRect(equalizerEnabledButton_, nullptr, FALSE);
                InvalidateRect(hwnd_, &bottomRect_, FALSE);
                SaveSettingsNow();
                return 0;
            case IDM_SETTINGS:
                ShowSettingsDialog();
                return 0;
            case IDM_LYRICS_SEARCH:
                OpenLyricsSearchDialog();
                return 0;
            default:
                break;
            }
        }
        const bool playlistCommand =
            (id >= IDM_PLAY_SELECTED && id <= IDM_CONVERT_FORMAT) ||
            (id >= IDM_IMPORT_PLAYLIST && id <= IDM_SORT_DURATION);
        if (playlistCommand) {
            ExecutePlaylistCommand(id);
            return 0;
        }
        break;
    }

    case WM_HSCROLL:
        if (reinterpret_cast<HWND>(lParam) == volumeSlider_) {
            UpdateVolumeFromSlider();
            if (LOWORD(wParam) != TB_THUMBTRACK) {
                SaveSettingsNow();
            }
            return 0;
        }
        if (reinterpret_cast<HWND>(lParam) == seekSlider_) {
            const int action = LOWORD(wParam);
            if (action == TB_ENDTRACK) {
                CommitSeek();
            } else if (audio_->IsLoaded()) {
                seeking_ = true;
                UpdateSeekPreview();
            }
            return 0;
        }
        break;

    case WM_VSCROLL: {
        HWND slider = reinterpret_cast<HWND>(lParam);
        for (int band = 0; band < MediaEnginePlayer::EqualizerBandCount; ++band) {
            if (slider == equalizerSliders_[static_cast<std::size_t>(band)]) {
                UpdateEqualizerFromSlider(band);
                if (LOWORD(wParam) != TB_THUMBTRACK) {
                    SaveSettingsNow();
                }
                return 0;
            }
        }
        break;
    }

    case WM_TIMER:
        if (wParam == IDT_UI_TIMER) {
            UpdateFade();
            UpdateProgress();
            return 0;
        }
        if (wParam == IDT_TRACK_TOOLTIP) {
            KillTimer(hwnd_, IDT_TRACK_TOOLTIP);
            const int item = pendingTrackTooltipItem_;
            pendingTrackTooltipItem_ = -1;
            ShowPlaylistTooltip(item);
            return 0;
        }
        if (wParam == IDT_TITLE_TOOLTIP) {
            KillTimer(hwnd_, IDT_TITLE_TOOLTIP);
            ShowTitleTooltip();
            return 0;
        }

        break;

    case WmAppMediaEvent:
        HandleMediaEvents();
        return 0;

    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wParam);
        const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        std::vector<std::wstring> files;
        for (UINT index = 0; index < count; ++index) {
            const UINT length = DragQueryFileW(drop, index, nullptr, 0);
            std::wstring path(length + 1, L'\0');
            DragQueryFileW(drop, index, path.data(), length + 1);
            path.resize(length);
            if (IsExistingDirectory(path)) {
                CollectFolderFiles(path, files);
            } else {
                files.push_back(path);
            }
        }
        DragFinish(drop);
        AddAudioFiles(files);
        InvalidateRect(hwnd_, &bottomRect_, FALSE);
        return 0;
    }

    case WM_CONTEXTMENU: {
        const HWND source = reinterpret_cast<HWND>(wParam);
        if (source == lyricsWindow_) {
            POINT screen{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            if (screen.x == -1 && screen.y == -1) {
                GetCursorPos(&screen);
            }
            ShowLyricsContextMenu(screen);
            return 0;
        }
        if (source == hwnd_ && miniMode_) {
            // 迷你模式下主窗口客户区（图标、频谱等）右键同样给出菜单。
            POINT screen{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            if (screen.x == -1 && screen.y == -1) {
                GetCursorPos(&screen);
            }
            ShowLogoMenu(&screen);
            return 0;
        }
        if (source == playlistBox_) {
            POINT screen{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            if (screen.x == -1 && screen.y == -1) {
                const int selected = static_cast<int>(SendMessageW(playlistBox_, LB_GETCURSEL, 0, 0));
                RECT item{};
                if (selected >= 0 && SendMessageW(playlistBox_, LB_GETITEMRECT, selected,
                    reinterpret_cast<LPARAM>(&item)) != LB_ERR) {
                    screen = { (item.left + item.right) / 2, (item.top + item.bottom) / 2 };
                    ClientToScreen(playlistBox_, &screen);
                } else {
                    GetCursorPos(&screen);
                }
            }
            ShowPlaylistMenu(screen);
            return 0;
        }
        break;
    }

    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<const NMHDR*>(lParam);
        if (header->code == TTN_POP && header->hwndFrom == tooltip_) {
            tooltipPlaylistItem_ = -1;
            // 提示框被收起（例如离开播放列表时的统一收起）后，标题图标提示
            // 需要重新经过停留计时才会再次显示。
            titleTipActive_ = 0;
            titleTipPending_ = 0;
            return 0;
        }
        if (header->code == TTN_GETDISPINFOW && header->hwndFrom == tooltip_) {
            auto* info = reinterpret_cast<NMTTDISPINFOW*>(lParam);
            tooltipText_.clear();
            tooltipPlaylistItem_ = -1;
            if (info->hdr.idFrom == IDC_MINIMIZE_BUTTON || info->hdr.idFrom == IDC_CLOSE_BUTTON) {
                tooltipText_ = info->hdr.idFrom == IDC_MINIMIZE_BUTTON ? L"最小化" : L"关闭播放器";
                info->lpszText = tooltipText_.data();
                return 0;
            }
            if (info->hdr.idFrom == IDI_APP_ICON) {
                tooltipText_ = L"主菜单";
                info->lpszText = tooltipText_.data();
                return 0;
            }
            if (info->hdr.idFrom == IDC_PLAYLIST_ADD_TOOL) {
                tooltipText_ = L"新建播放列表";
                info->lpszText = tooltipText_.data();
                return 0;
            }
            if (info->hdr.idFrom == IDC_PLAYLIST_SEARCH_TOOL) {
                tooltipText_ = playlistSearchActive_ ? L"关闭搜索" : L"搜索歌曲";
                info->lpszText = tooltipText_.data();
                return 0;
            }
            if (info->hdr.idFrom == IDC_PLAYLIST_INFO_TOOL) {
                tooltipText_ = settings_.trackInfoPopup ? L"关闭歌曲信息弹窗" : L"开启歌曲信息弹窗";
                info->lpszText = tooltipText_.data();
                return 0;
            }
            HWND control = reinterpret_cast<HWND>(info->hdr.idFrom);
            if (control == playlistBox_) {
                if (!settings_.trackInfoPopup) {
                    return 0;
                }
                POINT point{};
                GetCursorPos(&point);
                ScreenToClient(playlistBox_, &point);
                const LRESULT hit = SendMessageW(playlistBox_, LB_ITEMFROMPOINT, 0, POINTTOPOINTS(point));
                if (HIWORD(hit) == 0) {
                    const int index = static_cast<int>(LOWORD(hit));
                    tooltipPlaylistItem_ = index;
                    const auto id = static_cast<std::uint64_t>(SendMessageW(playlistBox_, LB_GETITEMDATA, index, 0));
                    if (const AudioTrack* track = playlist_.FindById(id)) {
                        const std::wstring& title = track->title.empty() ? track->DisplayName() : track->title;
                        tooltipText_ = L"标题：" + title +
                            L"\r\n艺术家：" + (track->artist.empty() ? L"未知" : track->artist) +
                            L"\r\n专辑：" + (track->album.empty() ? L"未知" : track->album) +
                            L"\r\n时长：" + (track->durationSeconds > 0.0 ?
                                ui::FormatTime(track->durationSeconds) : L"未知") +
                            L"\r\n格式：" + (track->Extension().empty() ? L"未知" : track->Extension()) +
                            L"\r\n路径：" + track->filePath;
                    }
                }
            } else if (control == pinButton_) {
                tooltipText_ = settings_.alwaysOnTop ? L"取消窗口置顶" : L"窗口置顶";
            } else if (control == miniButton_) {
                tooltipText_ = miniMode_ ? L"恢复完整界面" : L"迷你模式";
            } else if (control == minimizeButton_) {
                tooltipText_ = L"最小化";
            } else if (control == closeButton_) {
                tooltipText_ = L"关闭播放器";
            } else if (control == addFilesButton_) {
                tooltipText_ = L"添加音乐文件 (F8)";
            } else if (control == addFolderButton_) {
                tooltipText_ = L"添加文件夹中的音乐 (F9)";
            } else if (control == removeButton_) {
                tooltipText_ = L"移除选中音乐 (Delete)";
            } else if (control == clearButton_) {
                tooltipText_ = L"清空播放列表";
            } else if (control == lyricsButton_) {
                tooltipText_ = IsWindowVisible(lyricsWindow_) ? L"隐藏歌词窗口" : L"显示歌词窗口";
            } else if (control == listButton_) {
                tooltipText_ = IsWindowVisible(playlistWindow_) ? L"隐藏播放列表窗口" : L"显示播放列表窗口";
            } else if (control == equalizerButton_) {
                tooltipText_ = IsWindowVisible(equalizerWindow_) ? L"隐藏均衡器窗口 (F7)" :
                    L"显示均衡器窗口 (F7)";
            } else if (control == previousButton_) {
                tooltipText_ = L"上一曲 (F3)";
            } else if (control == playButton_) {
                tooltipText_ = audio_ && audio_->IsPlaying() ? L"暂停 (F1)" :
                    audio_ && audio_->IsPaused() ? L"继续播放 (F1)" : L"播放 (F1)";
            } else if (control == stopButton_) {
                tooltipText_ = L"停止播放 (F2)";
            } else if (control == nextButton_) {
                tooltipText_ = L"下一曲 (F4)";
            } else if (control == muteButton_) {
                tooltipText_ = settings_.isMuted ? L"取消静音 (F7)" : L"静音 (F7)";
            } else if (control == seekSlider_) {
                tooltipText_ = L"播放进度：点击或拖动定位";
            } else if (control == volumeSlider_) {
                tooltipText_ = L"音量：" + std::to_wstring(settings_.volume) + L"%（支持滚轮调节）";
            } else if (control == modeCombo_) {
                tooltipText_ = L"选择播放模式";
            } else if (control == equalizerEnabledButton_) {
                tooltipText_ = settings_.equalizerEnabled ? L"关闭均衡器" : L"启用均衡器";
            } else if (control == equalizerResetButton_) {
                tooltipText_ = L"重置为原始（平坦）音效";
            } else if (control == equalizerPresetCombo_) {
                tooltipText_ = L"选择均衡器效果";
            }
            info->lpszText = tooltipText_.empty() ? const_cast<LPWSTR>(L"") : tooltipText_.data();
            return 0;
        }
        break;
    }

    case WM_CLOSE:
        // 先保存再销毁：DestroyWindow 会先销毁其所有 owned 面板窗口，
        // 若等到 WM_DESTROY 再保存，面板已不存在，可见性与位置将丢失。
        if (!settingsSavedOnClose_) {
            SaveSettings();
            settingsSavedOnClose_ = true;
        }
        // 保存后立即隐藏所有窗口，避免等待音频/媒体库清理时窗口残留在屏幕上。
        ShowWindow(hwnd_, SW_HIDE);
        for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
            HWND panel = PanelHandle(kind);
            if (panel != nullptr) {
                ShowWindow(panel, SW_HIDE);
            }
        }
        if (desktopLyrics_ != nullptr) {
            desktopLyrics_->Hide();
        }
        if (fullscreenLyrics_ != nullptr) {
            fullscreenLyrics_->Hide();
        }
        DestroyWindow(hwnd_);
        return 0;

    case WM_DESTROY:
        closing_ = true;
        updateChecker_.reset();
        onlineLyricsWorker_.reset();
        metadataWorker_.reset();
        CloseLyricsSearchDialog();
        ShowWindow(hwnd_, SW_HIDE);
        RemoveTrayIcon();
        KillTimer(hwnd_, IDT_UI_TIMER);
        KillTimer(hwnd_, IDT_TRACK_TOOLTIP);
        DragAcceptFiles(hwnd_, FALSE);
        if (!settingsSavedOnClose_) {
            SaveSettings();
            settingsSavedOnClose_ = true;
        }
        // 先销毁面板，再关闭音频引擎，避免关闭过程中窗口残留。
        DestroyPanelWindows();
        if (audio_) {
            audio_->Shutdown();
        }
        mediaLibrary_.Stop();
        desktopLyrics_.reset();
        fullscreenLyrics_.reset();
        settingsDialog_ = nullptr;
        audio_.reset();
        PostQuitMessage(0);
        return 0;

    case WM_NCDESTROY: {
        HWND window = hwnd_;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        hwnd_ = nullptr;
        return DefWindowProcW(window, message, wParam, lParam);
    }
    }
    return DefWindowProcW(hwnd_, message, wParam, lParam);
}

bool MainWindow::CreateControls() {
    INITCOMMONCONTROLSEX commonControls{ sizeof(commonControls), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&commonControls);
    RecreateFonts();

    audio_ = std::make_unique<MediaEnginePlayer>(hwnd_);
    audio_->SetVolume(settings_.volume);
    audio_->SetMuted(settings_.isMuted);
    audio_->SetEqualizerEnabled(settings_.equalizerEnabled);
    for (int band = 0; band < MediaEnginePlayer::EqualizerBandCount; ++band) {
        audio_->SetEqualizerGain(band, settings_.equalizerGains[static_cast<std::size_t>(band)]);
    }

    pinButton_ = CreateOwnerButton(hwnd_, IDC_PIN_BUTTON, L"◇", normalFont_, false);
    logoButton_ = CreateOwnerButton(hwnd_, IDC_LOGO_BUTTON, AppTitle, boldFont_, false);
    miniButton_ = CreateOwnerButton(hwnd_, IDC_MINI_BUTTON, L"▣", normalFont_, false);
    minimizeButton_ = CreateOwnerButton(hwnd_, IDC_MINIMIZE_BUTTON, L"—", normalFont_, false);
    closeButton_ = CreateOwnerButton(hwnd_, IDC_CLOSE_BUTTON, L"×", titleFont_, false);
    addFilesButton_ = CreateOwnerButton(hwnd_, IDC_ADD_FILES_BUTTON, L"＋", normalFont_);
    addFolderButton_ = CreateOwnerButton(hwnd_, IDC_ADD_FOLDER_BUTTON, L"文", normalFont_);
    removeButton_ = CreateOwnerButton(hwnd_, IDC_REMOVE_BUTTON, L"移除", normalFont_);
    clearButton_ = CreateOwnerButton(hwnd_, IDC_CLEAR_BUTTON, L"清空", normalFont_);
    lyricsButton_ = CreateOwnerButton(hwnd_, IDC_LYRICS_BUTTON, L"词", normalFont_);
    listButton_ = CreateOwnerButton(hwnd_, IDC_LIST_BUTTON, L"表", normalFont_);
    equalizerButton_ = CreateOwnerButton(hwnd_, IDC_EQUALIZER_BUTTON, L"均", normalFont_);
    previousButton_ = CreateOwnerButton(hwnd_, IDC_PREVIOUS_BUTTON, L"|◀ 上一曲", normalFont_);
    playButton_ = CreateOwnerButton(hwnd_, IDC_PLAY_BUTTON, L"▶ 播放", boldFont_);
    stopButton_ = CreateOwnerButton(hwnd_, IDC_STOP_BUTTON, L"■ 停止", normalFont_);
    nextButton_ = CreateOwnerButton(hwnd_, IDC_NEXT_BUTTON, L"下一曲 ▶|", normalFont_);
    muteButton_ = CreateOwnerButton(hwnd_, IDC_MUTE_BUTTON, L"静音", normalFont_);

    modeCombo_ = CreateWindowExW(0, WC_COMBOBOXW, nullptr,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
        0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_MODE_COMBO), instance_, nullptr);
    playlistBox_ = CreateWindowExW(0, WC_LISTBOXW, nullptr,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | LBS_OWNERDRAWFIXED |
        LBS_EXTENDEDSEL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
        0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_PLAYLIST), instance_, nullptr);
    seekSlider_ = ui::CreateSliderControl(hwnd_, IDC_SEEK_SLIDER, instance_, false);
    volumeSlider_ = ui::CreateSliderControl(hwnd_, IDC_VOLUME_SLIDER, instance_, true);

    if (!pinButton_ || !miniButton_ || !minimizeButton_ || !closeButton_ || !addFilesButton_ || !addFolderButton_ ||
        !removeButton_ || !clearButton_ || !lyricsButton_ || !listButton_ || !equalizerButton_ ||
        !previousButton_ || !playButton_ || !stopButton_ || !nextButton_ || !muteButton_ ||
        !modeCombo_ || !playlistBox_ || !seekSlider_ || !volumeSlider_) {
        return false;
    }
    metadataWorker_ = std::make_unique<MetadataWorker>(hwnd_);
    onlineLyricsWorker_ = std::make_unique<OnlineLyricsWorker>(hwnd_, WmAppOnlineLyricsReady,
        WmAppOnlineLyricsSearch);
    UseHandCursorForCombo(modeCombo_);

    const HWND fontControls[] = { modeCombo_, playlistBox_, seekSlider_, volumeSlider_ };
    for (HWND control : fontControls) {
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(normalFont_), TRUE);
    }

    const wchar_t* modes[] = { L"顺序播放", L"列表循环", L"单曲循环", L"随机播放" };
    for (const wchar_t* mode : modes) {
        SendMessageW(modeCombo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(mode));
    }
    SendMessageW(modeCombo_, CB_SETCURSEL, static_cast<int>(settings_.playbackMode), 0);

    SendMessageW(playlistBox_, LB_SETITEMHEIGHT, 0, ui::Scale(30, dpi_));
    SendMessageW(seekSlider_, TBM_SETRANGE, TRUE, MAKELONG(0, SeekRange));
    SendMessageW(seekSlider_, TBM_SETPAGESIZE, 0, 50);
    SendMessageW(seekSlider_, TBM_SETLINESIZE, 0, 5);
    SendMessageW(volumeSlider_, TBM_SETRANGE, TRUE, MAKELONG(0, 100));
    SendMessageW(volumeSlider_, TBM_SETPAGESIZE, 0, 10);
    SendMessageW(volumeSlider_, TBM_SETLINESIZE, 0, 1);
    SendMessageW(volumeSlider_, TBM_SETPOS, TRUE, settings_.volume);
    UpdateSliderColors();

    tooltip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
        CW_USEDEFAULT, CW_USEDEFAULT, hwnd_, nullptr, instance_, nullptr);
    if (tooltip_ != nullptr) {
        const auto addTool = [this](HWND control) {
            if (control == nullptr) {
                return;
            }
            TOOLINFOW tool{ sizeof(tool) };
            tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            tool.hwnd = hwnd_;
            tool.uId = reinterpret_cast<UINT_PTR>(control);
            tool.lpszText = LPSTR_TEXTCALLBACKW;
            SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
        };
        const HWND controls[] = { pinButton_, miniButton_,
            addFilesButton_, addFolderButton_, removeButton_, clearButton_, lyricsButton_, listButton_,
            equalizerButton_, previousButton_, playButton_, stopButton_, nextButton_, muteButton_,
            seekSlider_, volumeSlider_, modeCombo_ };
        for (HWND control : controls) {
            addTool(control);
        }
        TOOLINFOW playlistTool{ sizeof(playlistTool) };
        playlistTool.uFlags = TTF_IDISHWND | TTF_TRACK | TTF_ABSOLUTE;
        playlistTool.hwnd = hwnd_;
        playlistTool.uId = reinterpret_cast<UINT_PTR>(playlistBox_);
        playlistTool.lpszText = LPSTR_TEXTCALLBACKW;
        SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&playlistTool));
        TOOLINFOW iconTool{ sizeof(iconTool) };
        iconTool.uFlags = TTF_SUBCLASS;
        iconTool.hwnd = hwnd_;
        iconTool.uId = IDI_APP_ICON;
        iconTool.rect = RECT{ ui::Scale(8, dpi_), ui::Scale(4, dpi_),
            ui::Scale(24, dpi_), ui::Scale(20, dpi_) };
        iconTool.lpszText = LPSTR_TEXTCALLBACKW;
        SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&iconTool));
        // 最小化/关闭图标直接画在主窗口上（没有独立子窗口）。按矩形区域注册的提示
        // 在本窗口上不会触发（实测悬停无提示），改为跟踪式提示，由主窗口自行
        // 判断悬停并定位，见 UpdateTitleTooltip / ShowTitleTooltip。
        const UINT titleIds[] = { IDC_MINIMIZE_BUTTON, IDC_CLOSE_BUTTON };
        for (UINT id : titleIds) {
            TOOLINFOW titleTool{ sizeof(titleTool) };
            titleTool.uFlags = TTF_TRACK | TTF_ABSOLUTE;
            titleTool.hwnd = hwnd_;
            titleTool.uId = id;
            titleTool.lpszText = LPSTR_TEXTCALLBACKW;
            SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&titleTool));
        }
        SendMessageW(tooltip_, TTM_SETMAXTIPWIDTH, 0, ui::Scale(600, dpi_));
    }

    DragAcceptFiles(hwnd_, TRUE);
    SetTimer(hwnd_, IDT_UI_TIMER, 28, nullptr);

    if (settings_.playlists.empty()) {
        settings_.playlists.push_back(SavedPlaylist{ L"默认列表", settings_.playlist, settings_.currentTrackPath });
    }
    currentPlaylistIndex_ = std::clamp(settings_.currentPlaylistIndex, 0,
        std::max(0, static_cast<int>(settings_.playlists.size()) - 1));
    const SavedPlaylist& activePlaylist = settings_.playlists[static_cast<std::size_t>(currentPlaylistIndex_)];
    playlist_.AddFiles(activePlaylist.tracks);
    UpdateTrackDurations();
    if (const AudioTrack* current = playlist_.FindByPath(activePlaylist.currentTrackPath)) {
        playlist_.SetCurrentById(current->id);
    } else {
        playlist_.SelectFirst();
    }
    RefreshPlaylist(true);
    LoadLyrics(playlist_.CurrentTrack());
    if (!CreatePanelWindows()) {
        return false;
    }

    // 媒体库：加载已保存目录；若启用自动更新则后台监听，变化后回传 UI 线程刷新。
    mediaLibrary_.SetFolders(settings_.mediaLibraryFolders, settings_.mediaLibraryAutoUpdate,
        [this] { PostMessageW(hwnd_, WmAppMediaLibraryChanged, 0, 0); });

    // 桌面歌词与全屏歌词窗口（始终创建，按设置决定是否显示）。
    desktopLyrics_ = std::make_unique<DesktopLyricsWindow>();
    desktopLyrics_->Create(instance_, settings_.desktopLyrics, [this] {
        if (desktopLyrics_ != nullptr) {
            desktopLyrics_->SaveSettings(settings_.desktopLyrics);
        }
        settings_.desktopLyrics.visible = false;
        ApplyDesktopLyrics();
        SaveSettingsNow();
        if (settingsDialog_ != nullptr && IsWindow(settingsDialog_)) {
            CheckDlgButton(settingsDialog_, IDC_LRC_DESKTOP, BST_UNCHECKED);
        }
        if (lyricsWindow_ != nullptr) {
            InvalidateRect(lyricsWindow_, nullptr, FALSE);
        }
    });
    desktopLyrics_->SetLyrics(currentLyric_);

    fullscreenLyrics_ = std::make_unique<FullscreenLyricsWindow>();
    fullscreenLyrics_->Create(instance_, [this] {
        settings_.lyricsFullscreen = false;
        ApplyFullscreen();
        SaveSettingsNow();
        if (settingsDialog_ != nullptr && IsWindow(settingsDialog_)) {
            CheckDlgButton(settingsDialog_, IDC_LRC_FULLSCREEN, BST_UNCHECKED);
        }
    });
    SyncFullscreenLyrics();

    ApplyDesktopLyrics();
    ApplyFullscreen();
    ApplyLyricsAutoFit();

    Layout();
    UpdateTransportState();
    // 启动时自动播放上次的歌曲（仅当文件仍然存在）。
    if (settings_.autoPlayOnStartup) {
        const AudioTrack* track = playlist_.CurrentTrack();
        if (track != nullptr && IsExistingFile(track->filePath)) {
            PlayTrack(*track);
        }
    }
    return true;
}

void MainWindow::RecreateFonts() {
    DeleteFonts();
    normalFont_ = ui::CreateUiFont(dpi_, 9, FW_NORMAL);
    boldFont_ = ui::CreateUiFont(dpi_, 9, FW_SEMIBOLD);
    titleFont_ = ui::CreateUiFont(dpi_, 10, FW_SEMIBOLD);
    timeFont_ = ui::CreateUiFont(dpi_, 22, FW_NORMAL, true);
    const int lyricSize = std::clamp(settings_.panelLyricsFontSize, 12, 28);
    const wchar_t* lyricFace = settings_.lyricsFontFace.c_str();
    lyricFont_ = ui::CreateUiFont(dpi_, lyricSize, FW_SEMIBOLD, false, lyricFace);
    lyricSideFont_ = ui::CreateUiFont(dpi_,
        std::max(9, static_cast<int>(std::lround(lyricSize * 0.8))), FW_NORMAL, false, lyricFace);
    lyricSideFarFont_ = ui::CreateUiFont(dpi_,
        std::max(9, static_cast<int>(std::lround(lyricSize * 0.65))), FW_NORMAL, false, lyricFace);
    smallFont_ = ui::CreateUiFont(dpi_, 8, FW_NORMAL);
    monoFont_ = ui::CreateUiFont(dpi_, 8, FW_NORMAL, true);

    std::vector<HWND> controls{ pinButton_, logoButton_, miniButton_, minimizeButton_, closeButton_, addFilesButton_,
        addFolderButton_, removeButton_, clearButton_, lyricsButton_, listButton_, equalizerButton_,
        modeCombo_, playlistBox_, seekSlider_, previousButton_, playButton_, stopButton_, nextButton_,
        volumeSlider_, muteButton_, equalizerEnabledButton_, equalizerPresetCombo_ };
    controls.insert(controls.end(), equalizerSliders_.begin(), equalizerSliders_.end());
    for (HWND control : controls) {
        if (control != nullptr) {
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(normalFont_), TRUE);
        }
    }
    if (equalizerPresetCombo_ != nullptr) {
        SendMessageW(equalizerPresetCombo_, WM_SETFONT, reinterpret_cast<WPARAM>(normalFont_), TRUE);
        SendMessageW(equalizerPresetCombo_, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), ui::Scale(18, dpi_));
        SendMessageW(equalizerPresetCombo_, CB_SETITEMHEIGHT, 0, ui::Scale(22, dpi_));
    }
}

void MainWindow::DeleteFonts() {
    HFONT* fonts[] = { &normalFont_, &boldFont_, &titleFont_, &timeFont_, &lyricFont_,
        &lyricSideFont_, &lyricSideFarFont_, &smallFont_, &monoFont_ };
    for (HFONT* font : fonts) {
        if (*font != nullptr) {
            DeleteObject(*font);
            *font = nullptr;
        }
    }
}

void MainWindow::ShowLyricsContextMenu(POINT screen) {
    const bool desktopVisible = desktopLyrics_ != nullptr && desktopLyrics_->IsVisible();
    const bool fullVisible = fullscreenLyrics_ != nullptr && fullscreenLyrics_->IsVisible();
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }
    // 先搜索、后编辑：搜索用于换一份歌词，编辑用于改当前这份。
    AppendMenuW(menu, MF_STRING, IDM_LYRICS_SEARCH, L"搜索歌词…");
    if (lyricsEditor_ != nullptr) {
        AppendMenuW(menu, MF_STRING, IDM_SAVE_LYRICS_EDIT, L"保存歌词");
        AppendMenuW(menu, MF_STRING, IDM_CANCEL_LYRICS_EDIT, L"取消编辑");
    } else {
        AppendMenuW(menu, MF_STRING, IDM_EDIT_LYRICS, L"编辑歌词");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (settings_.lyricsKaraoke ? MF_CHECKED : MF_UNCHECKED),
        IDM_LYRICS_KARAOKE, L"卡拉OK模式");
    AppendMenuW(menu, MF_STRING | (desktopVisible ? MF_CHECKED : MF_UNCHECKED),
        IDM_LYRICS_DESKTOP, L"桌面歌词");
    AppendMenuW(menu, MF_STRING | (fullVisible ? MF_CHECKED : MF_UNCHECKED),
        IDM_LYRICS_FULLSCREEN, L"全屏歌词");
    SetForegroundWindow(hwnd_);
    const UINT command = TrackPopupMenu(menu,
        TPM_RIGHTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_NONOTIFY,
        screen.x, screen.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
    if (command == IDM_EDIT_LYRICS) {
        ToggleLyricsEditor();
    } else if (command == IDM_LYRICS_SEARCH) {
        OpenLyricsSearchDialog();
    } else if (command == IDM_SAVE_LYRICS_EDIT) {
        SaveLyricsEditor();
    } else if (command == IDM_CANCEL_LYRICS_EDIT) {
        CloseLyricsEditor(false);
    } else if (command == IDM_LYRICS_KARAOKE) {
        settings_.lyricsKaraoke = !settings_.lyricsKaraoke;
        const double karaokeProgress = CurrentKaraokeProgress();
        if (lyricsWindow_ != nullptr) {
            InvalidateRect(lyricsWindow_, nullptr, FALSE);
        }
        if (desktopLyrics_ != nullptr) {
            desktopLyrics_->SetKaraokeProgress(karaokeProgress);
        }
        if (fullscreenLyrics_ != nullptr) {
            fullscreenLyrics_->SetKaraokeProgress(karaokeProgress);
        }
        SaveSettingsNow();
    } else if (command == IDM_LYRICS_DESKTOP) {
        ToggleDesktopLyrics();
    } else if (command == IDM_LYRICS_FULLSCREEN) {
        ToggleFullscreenLyrics();
    }
}

void MainWindow::ShowLogoMenu(POINT* screenPoint) {
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }
    AppendMenuW(menu, MF_STRING, IDC_ADD_FILES_BUTTON, L"添加音乐文件...\tF9");
    AppendMenuW(menu, MF_STRING, IDC_ADD_FOLDER_BUTTON, L"添加文件夹...");
    AppendMenuW(menu, MF_STRING, IDM_SETTINGS, L"开锁哥选项...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (IsWindowVisible(lyricsWindow_) ? MF_CHECKED : MF_UNCHECKED),
        IDC_LYRICS_BUTTON, L"歌词窗口");
    AppendMenuW(menu, MF_STRING, IDM_LYRICS_SEARCH, L"搜索歌词...");
    AppendMenuW(menu, MF_STRING | (IsWindowVisible(playlistWindow_) ? MF_CHECKED : MF_UNCHECKED),
        IDC_LIST_BUTTON, L"播放列表窗口");
    AppendMenuW(menu, MF_STRING | (IsWindowVisible(equalizerWindow_) ? MF_CHECKED : MF_UNCHECKED),
        IDC_EQUALIZER_BUTTON, L"均衡器窗口");

    HMENU modeMenu = CreatePopupMenu();
    const wchar_t* modeNames[] = { L"顺序播放", L"列表循环", L"单曲循环", L"随机播放" };
    for (int mode = 0; mode < 4; ++mode) {
        AppendMenuW(modeMenu, MF_STRING | (static_cast<int>(settings_.playbackMode) == mode ? MF_CHECKED : MF_UNCHECKED),
            IDM_MODE_ORDER + mode, modeNames[mode]);
    }
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(modeMenu), L"播放模式");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (settings_.alwaysOnTop ? MF_CHECKED : MF_UNCHECKED),
        IDC_PIN_BUTTON, L"窗口置顶");
    AppendMenuW(menu, MF_STRING, IDC_CLOSE_BUTTON, L"退出播放器");

    RECT windowRect{};
    GetWindowRect(hwnd_, &windowRect);
    const int iconX = skin_.IsLoaded() ? 6 : 8;
    int menuX = windowRect.left + ui::Scale(iconX, dpi_);
    int menuY = windowRect.top + titleRect_.bottom;
    // 迷你模式右键时直接在鼠标位置弹出菜单。
    if (screenPoint != nullptr) {
        menuX = screenPoint->x;
        menuY = screenPoint->y;
    }
    SetForegroundWindow(hwnd_);
    const UINT command = TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_NONOTIFY,
        menuX, menuY, 0, hwnd_, nullptr);
    DestroyMenu(menu);
    if (command >= IDM_MODE_ORDER && command <= IDM_MODE_SHUFFLE) {
        const int selected = static_cast<int>(command - IDM_MODE_ORDER);
        SendMessageW(modeCombo_, CB_SETCURSEL, selected, 0);
        SendMessageW(hwnd_, WM_COMMAND, MAKEWPARAM(IDC_MODE_COMBO, CBN_SELCHANGE),
            reinterpret_cast<LPARAM>(modeCombo_));
    } else if (command != 0) {
        SendMessageW(hwnd_, WM_COMMAND, MAKEWPARAM(command, BN_CLICKED), 0);
    }
}

void MainWindow::ToggleMiniMode(bool saveSettings) {
    if (hwnd_ == nullptr) {
        return;
    }

    if (!miniMode_) {
        if (IsZoomed(hwnd_)) {
            WINDOWPLACEMENT placement{ sizeof(placement) };
            if (GetWindowPlacement(hwnd_, &placement)) {
                normalWindowRect_ = placement.rcNormalPosition;
                hasNormalWindowRect_ = true;
            }
        } else {
            hasNormalWindowRect_ = GetWindowRect(hwnd_, &normalWindowRect_) != FALSE;
        }

        hasLyricsBeforeMini_ = false;
        RECT lyricsBounds{};
        if (lyricsWindow_ != nullptr && GetWindowRect(lyricsWindow_, &lyricsBounds)) {
            lyricsBeforeMini_.x = lyricsBounds.left;
            lyricsBeforeMini_.y = lyricsBounds.top;
            lyricsBeforeMini_.width = Width(lyricsBounds);
            lyricsBeforeMini_.height = Height(lyricsBounds);
            lyricsBeforeMini_.visible = IsWindowVisible(lyricsWindow_) != FALSE;
            lyricsBeforeMini_.attached = panelAttached_[static_cast<std::size_t>(PanelKind::Lyrics)];
            lyricsBeforeMini_.offsetX = panelOffsets_[static_cast<std::size_t>(PanelKind::Lyrics)].x;
            lyricsBeforeMini_.offsetY = panelOffsets_[static_cast<std::size_t>(PanelKind::Lyrics)].y;
            hasLyricsBeforeMini_ = true;
        }

        for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
            const std::size_t index = static_cast<std::size_t>(kind);
            HWND panel = PanelHandle(kind);
            panelsBeforeMini_[index] = panel != nullptr && IsWindowVisible(panel) != FALSE;
            if (panel != nullptr) {
                ShowWindow(panel, SW_HIDE);
            }
        }

        miniMode_ = true;
        SetWindowTextW(miniButton_, L"❐");
        // 迷你模式下也显示托盘图标，右键可直接使用主菜单。
        AddTrayIcon();
        // 迷你模式不占用任务栏，仅保留桌面上的迷你窗口。
        LONG_PTR exStyle = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
        exStyle = (exStyle & ~WS_EX_APPWINDOW) | WS_EX_TOOLWINDOW;
        SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, exStyle);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
            SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (IsZoomed(hwnd_)) {
            ShowWindow(hwnd_, SW_RESTORE);
        }

        RECT current = hasNormalWindowRect_ ? normalWindowRect_ : RECT{};
        if (!hasNormalWindowRect_) {
            GetWindowRect(hwnd_, &current);
        }
        if (settings_.miniWindowX && settings_.miniWindowY) {
            current.left = *settings_.miniWindowX;
            current.top = *settings_.miniWindowY;
        }
        const RECT workArea = WorkAreaForMonitor(
            MonitorFromRect(&current, MONITOR_DEFAULTTONEAREST));
        const SkinLayoutSpec miniSpec = CurrentSkinLayout();
        const int width = std::min(ui::Scale(miniSpec.miniWidth, dpi_), Width(workArea));
        const int height = std::min(ui::Scale(miniSpec.miniHeight, dpi_), Height(workArea));
        const int x = std::clamp(current.left, workArea.left, std::max(workArea.left, workArea.right - width));
        const int y = std::clamp(current.top, workArea.top, std::max(workArea.top, workArea.bottom - height));
        SetWindowPos(hwnd_, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        if (panelsBeforeMini_[static_cast<std::size_t>(PanelKind::Lyrics)]) {
            ShowPanel(PanelKind::Lyrics, true);
        }
    } else {
        RememberMiniLyricsLayout();
        RECT miniBounds{};
        if (GetWindowRect(hwnd_, &miniBounds)) {
            settings_.miniWindowX = miniBounds.left;
            settings_.miniWindowY = miniBounds.top;
        }
        miniMode_ = false;
        SetWindowTextW(miniButton_, L"▣");
        // 退出迷你模式后移除托盘图标（最小化到托盘时保留）。
        if (!minimizedToTray_) {
            RemoveTrayIcon();
        }
        // 退出迷你模式后恢复任务栏图标。
        LONG_PTR exStyle = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
        exStyle = (exStyle & ~WS_EX_TOOLWINDOW) | WS_EX_APPWINDOW;
        SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, exStyle);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
            SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        RECT restored = normalWindowRect_;
        if (!hasNormalWindowRect_) {
            GetWindowRect(hwnd_, &restored);
        }
        const SkinLayoutSpec normalSpec = CurrentSkinLayout();
        restored.right = restored.left + ui::Scale(normalSpec.width, dpi_);
        restored.bottom = restored.top + ui::Scale(normalSpec.height, dpi_);
        SetWindowPos(hwnd_, nullptr, restored.left, restored.top, Width(restored), Height(restored),
            SWP_NOZORDER | SWP_NOACTIVATE);
        hasNormalWindowRect_ = false;
        if (lyricsWindow_ != nullptr) {
            const std::size_t lyricsIndex = static_cast<std::size_t>(PanelKind::Lyrics);
            panelsBeforeMini_[lyricsIndex] = panelsBeforeMini_[lyricsIndex] ||
                IsWindowVisible(lyricsWindow_) != FALSE;
            SavedWindowBounds normalLyrics = hasLyricsBeforeMini_ ? lyricsBeforeMini_ :
                settings_.lyricsWindow.value_or(SavedWindowBounds{});
            if (!hasLyricsBeforeMini_ && !settings_.lyricsWindow) {
                RECT currentLyrics{};
                GetWindowRect(lyricsWindow_, &currentLyrics);
                normalLyrics.x = currentLyrics.left;
                normalLyrics.y = currentLyrics.top;
            }
            panelAttached_[lyricsIndex] = normalLyrics.attached;
            panelOffsets_[lyricsIndex] = POINT{ normalLyrics.offsetX, normalLyrics.offsetY };
            SetWindowPos(lyricsWindow_, nullptr, normalLyrics.x, normalLyrics.y,
                normalLyrics.width, normalLyrics.height, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        hasLyricsBeforeMini_ = false;
        miniLyricsLayoutActive_ = false;
        for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
            const std::size_t index = static_cast<std::size_t>(kind);
            if (panelsBeforeMini_[index]) {
                ShowPanel(kind, true);
            }
            panelsBeforeMini_[index] = false;
        }
    }
    Layout();
    InvalidateRect(hwnd_, nullptr, FALSE);
    if (saveSettings) {
        SaveSettingsNow();
    }
}

void MainWindow::UpdateSpectrum() {
    std::array<float, MediaEnginePlayer::SpectrumBandCount> target{};
    const bool playing = audio_ && audio_->IsLoaded() && audio_->IsPlaying();
    if (playing) {
        target = audio_->GetSpectrum();
    }
    bool active = playing;
    for (std::size_t band = 0; band < spectrum_.size(); ++band) {
        const float value = std::isfinite(target[band]) ? std::clamp(target[band], 0.0f, 1.0f) : 0.0f;
        const float smoothing = value > spectrum_[band] ? 0.65f : 0.26f;
        spectrum_[band] += (value - spectrum_[band]) * smoothing;
        if (std::fabs(value - spectrum_[band]) < 0.002f) {
            spectrum_[band] = value;
        }
        if (spectrum_[band] > 0.001f) {
            active = true;
        }
        spectrumPeaks_[band] = std::max(spectrum_[band], spectrumPeaks_[band] - 0.015f);
    }
    if (playing) {
        visualTime_ += 0.04f;
    }

    // 采样时域波形，保留最近若干帧形成示波残影。
    if (playing) {
        const auto waveform = audio_->GetWaveform();
        auto& trace = scopeTraces_[static_cast<std::size_t>(scopeTraceNext_)];
        for (int i = 0; i < ScopePointCount; ++i) {
            const std::size_t source = static_cast<std::size_t>(i) * waveform.size() /
                static_cast<std::size_t>(ScopePointCount);
            trace[static_cast<std::size_t>(i)] = std::clamp(waveform[source], -1.0f, 1.0f);
        }
        scopeTraceNext_ = (scopeTraceNext_ + 1) % ScopeTraceCount;
        scopeTraceCount_ = std::min(scopeTraceCount_ + 1, ScopeTraceCount);
    }
    // 未播放且频谱已归零时不再重绘，空闲状态不占用 UI 线程。
    if (active || spectrumSliderActive_) {
        if (seekSlider_ != nullptr) {
            ui::SetSliderSpectrum(seekSlider_, spectrum_.data(), spectrumPeaks_.data(),
                static_cast<int>(spectrum_.size()));
        }
    }
    spectrumSliderActive_ = active;
    if (!active) {
        return;
    }
    if (!miniMode_) {
        InvalidateRect(hwnd_, &screenRect_, FALSE);
    } else {
        RECT visual{ ui::Scale(133, dpi_), ui::Scale(2, dpi_), ui::Scale(173, dpi_), ui::Scale(23, dpi_) };
        InvalidateRect(hwnd_, &visual, FALSE);
    }
}

void MainWindow::EnsureVisualBuffer(HDC dc, int width, int height) {
    if (width <= 0 || height <= 0) {
        return;
    }
    if (visualDc_ != nullptr && visualWidth_ == width && visualHeight_ == height) {
        return;
    }
    ReleaseVisualBuffer();
    visualDc_ = CreateCompatibleDC(dc);
    if (visualDc_ == nullptr) {
        return;
    }
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    visualBitmap_ = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (visualBitmap_ == nullptr) {
        DeleteDC(visualDc_);
        visualDc_ = nullptr;
        return;
    }
    visualBits_ = bits;
    visualOldBitmap_ = SelectObject(visualDc_, visualBitmap_);
    visualWidth_ = width;
    visualHeight_ = height;
}

void MainWindow::ReleaseVisualBuffer() {
    if (visualDc_ != nullptr) {
        if (visualOldBitmap_ != nullptr) {
            SelectObject(visualDc_, visualOldBitmap_);
        }
        DeleteDC(visualDc_);
        visualDc_ = nullptr;
    }
    if (visualBitmap_ != nullptr) {
        DeleteObject(visualBitmap_);
        visualBitmap_ = nullptr;
    }
    visualOldBitmap_ = nullptr;
    visualBits_ = nullptr;
    visualWidth_ = 0;
    visualHeight_ = 0;
}

void MainWindow::DrawSpectrumVariant(HDC dc, const RECT& area, bool usingSkin) {
    const int w = Width(area);
    const int h = Height(area);
    if (w <= 0 || h <= 0) {
        return;
    }
    switch (visualMode_ % 3) {
    case 1:
        DrawSpectrumBars(dc, area);
        break;
    case 2:
        DrawOscilloscope(dc, area);
        break;
    default:
        DrawClassicPillars(dc, area, usingSkin);
        break;
    }
}

// 空闲待机视觉：一组左右对称、高低起伏的柔和频谱柱，替代纯黑空洞。
// 用 accent 从底到顶渐变，柱顶加亮点，整体克制、不喧宾夺主。
void MainWindow::DrawIdleVisual(HDC dc, const RECT& area,
                                const SkinManager::Palette& palette) {
    const int w = Width(area);
    const int h = Height(area);
    if (w <= 0 || h <= 0) {
        return;
    }
    constexpr int bars = 27;
    const int slot = w / bars;
    if (slot < 1) {
        return;
    }
    const int barWidth = std::max(2, slot - ui::Scale(2, dpi_));
    const int baseY = area.bottom - ui::Scale(3, dpi_);

    const auto blend = [](COLORREF a, COLORREF b, double t) -> COLORREF {
        const int rr = static_cast<int>(GetRValue(a) * (1.0 - t) + GetRValue(b) * t);
        const int gg = static_cast<int>(GetGValue(a) * (1.0 - t) + GetGValue(b) * t);
        const int bb = static_cast<int>(GetBValue(a) * (1.0 - t) + GetBValue(b) * t);
        return RGB(rr, gg, bb);
    };

    // 固定包络：中间高、两端低的柔和山形，叠加少量起伏避免呆板。
    const double envelope[bars] = {
        0.10, 0.14, 0.18, 0.24, 0.20, 0.28, 0.38, 0.32, 0.46, 0.58, 0.48, 0.66, 0.80,
        0.68, 0.52, 0.60, 0.42, 0.34, 0.44, 0.30, 0.26, 0.20, 0.24, 0.16, 0.14, 0.10, 0.08
    };
    for (int i = 0; i < bars; ++i) {
        const int x = area.left + i * slot + (slot - barWidth) / 2;
        const int barHeight = std::max(ui::Scale(2, dpi_),
            static_cast<int>(envelope[i] * (h - ui::Scale(8, dpi_))));
        const int top = baseY - barHeight;
        // 自底向上分三段渐变，颜色从 accentDim 过渡到 accent。
        const int segment = std::max(2, barHeight / 3);
        for (int part = 0; part < 3; ++part) {
            const int y0 = baseY - part * segment;
            const int y1 = std::max(top, y0 - segment);
            if (y1 >= y0) {
                continue;
            }
            const COLORREF color = blend(palette.accentDim, palette.accent,
                (2 - part) / 2.0);
            const HBRUSH brush = CreateSolidBrush(color);
            RECT piece{ x, y1, x + barWidth, y0 };
            FillRect(dc, &piece, brush);
            DeleteObject(brush);
        }
        // 柱顶亮点。
        RECT cap{ x, top, x + barWidth, std::min(top + ui::Scale(2, dpi_), baseY) };
        const HBRUSH capBrush = CreateSolidBrush(palette.text);
        FillRect(dc, &cap, capBrush);
        DeleteObject(capBrush);
    }
}

// 第一版立柱频谱：18 根粗柱，柱顶带高亮。
void MainWindow::DrawClassicPillars(HDC dc, const RECT& area, bool usingSkin) {
    const int w = Width(area);
    const int h = Height(area);
    if (w <= 0 || h <= 0) {
        return;
    }
    constexpr std::size_t bands = 18;
    std::array<float, bands> values{};
    for (std::size_t band = 0; band < bands; ++band) {
        const std::size_t begin = band * spectrum_.size() / bands;
        const std::size_t end = (band + 1) * spectrum_.size() / bands;
        float value = 0.0f;
        for (std::size_t source = begin; source < end; ++source) {
            value = std::max(value, spectrum_[source]);
        }
        values[band] = std::clamp(value, 0.0f, 1.0f);
    }

    const SkinManager::Palette& palette = skin_.CurrentPalette();
    const COLORREF barColor = usingSkin ? palette.accent : RGB(40, 178, 218);
    const COLORREF capColor = usingSkin ? palette.text : RGB(137, 238, 255);
    const int gap = std::max(1, ui::Scale(1, dpi_));
    const HBRUSH barBrush = CreateSolidBrush(barColor);
    const HBRUSH capBrush = CreateSolidBrush(capColor);
    for (std::size_t band = 0; band < bands; ++band) {
        const int left = area.left + static_cast<int>(band) * w / static_cast<int>(bands);
        const int right = area.left + static_cast<int>(band + 1) * w / static_cast<int>(bands) - gap;
        if (right <= left) {
            continue;
        }
        const int magnitude = std::clamp(static_cast<int>(std::lround(values[band] * h)), 0, h);
        if (magnitude <= 0) {
            continue;
        }
        RECT bar{ left, area.bottom - magnitude, right, area.bottom };
        FillRect(dc, &bar, barBrush);
        RECT cap{ bar.left, bar.top, bar.right, std::min(bar.bottom, bar.top + gap) };
        FillRect(dc, &cap, capBrush);
    }
    DeleteObject(capBrush);
    DeleteObject(barBrush);
}

// 频谱分析：细密频带 + 自底向上蓝→黄→红的渐变 + 白色峰值点。
void MainWindow::DrawSpectrumBars(HDC dc, const RECT& area) {
    const int w = Width(area);
    const int h = Height(area);
    EnsureVisualBuffer(dc, w, h);
    if (visualBits_ == nullptr) {
        return;
    }
    auto* pixels = static_cast<std::uint32_t*>(visualBits_);
    std::fill(pixels, pixels + static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0u);

    // 皮肤模式：色谱从 accentDim 平滑过渡到 accent，顶部再提到文字亮点；
    // 经典界面（无皮肤）保留原来的蓝→黄→红特效色谱。
    const bool themed = skin_.IsLoaded();
    const SkinManager::Palette& skinPalette = skin_.CurrentPalette();
    const auto colorRefToInt = [](COLORREF c) -> std::uint32_t {
        return (static_cast<std::uint32_t>(GetRValue(c)) << 16) |
            (static_cast<std::uint32_t>(GetGValue(c)) << 8) |
            static_cast<std::uint32_t>(GetBValue(c));
    };
    const std::uint32_t skinLow = colorRefToInt(skinPalette.accentDim);
    const std::uint32_t skinMid = colorRefToInt(skinPalette.accent);
    const std::uint32_t skinHigh = colorRefToInt(
        ShadeColor(skinPalette.accent, 0.35));
    const auto palette = [themed, skinLow, skinMid, skinHigh](float t) -> std::uint32_t {
        if (themed) {
            const auto mixInt = [](std::uint32_t a, std::uint32_t b, float k) -> std::uint32_t {
                const auto ch = [a, b, k](int shift) -> std::uint32_t {
                    const int av = static_cast<int>((a >> shift) & 0xFF);
                    const int bv = static_cast<int>((b >> shift) & 0xFF);
                    return static_cast<std::uint32_t>(av * (1.0f - k) + bv * k + 0.5f);
                };
                return (ch(16) << 16) | (ch(8) << 8) | ch(0);
            };
            if (t < 0.65f) {
                return mixInt(skinLow, skinMid, std::clamp(t / 0.65f, 0.0f, 1.0f));
            }
            return mixInt(skinMid, skinHigh, std::clamp((t - 0.65f) / 0.35f, 0.0f, 1.0f));
        }
        float r = 0.0f;
        float g = 0.0f;
        float b = 0.0f;
        if (t < 0.4f) {
            const float k = std::clamp(t / 0.4f, 0.0f, 1.0f);
            r = 255.0f * k;
            g = 128.0f + 127.0f * k;
            b = 255.0f * (1.0f - k);
        } else {
            const float k = std::clamp((t - 0.4f) / 0.6f, 0.0f, 1.0f);
            r = 255.0f;
            g = 255.0f * (1.0f - k);
            b = 128.0f * k;
        }
        return (static_cast<std::uint32_t>(r + 0.5f) << 16) |
            (static_cast<std::uint32_t>(g + 0.5f) << 8) |
            static_cast<std::uint32_t>(b + 0.5f);
    };

    std::vector<std::uint32_t> rowColor(static_cast<std::size_t>(h));
    for (int y = 0; y < h; ++y) {
        const float t = h > 1 ? static_cast<float>(h - 1 - y) / static_cast<float>(h - 1) : 0.0f;
        rowColor[static_cast<std::size_t>(y)] = palette(t);
    }

    // 连续频谱：逐像素采样频段，形成平滑的渐变填充带，不再显示为一根根立柱。
    const int bandCount = static_cast<int>(spectrum_.size());
    const int seed = static_cast<int>(visualTime_ * 8.0f);
    std::vector<float> values(static_cast<std::size_t>(w));
    std::vector<float> peaks(static_cast<std::size_t>(w));
    float frameMax = 0.0f;
    for (int x = 0; x < w; ++x) {
        const float position = w > 1
            ? static_cast<float>(x) * static_cast<float>(bandCount - 1) / static_cast<float>(w - 1)
            : 0.0f;
        const int low = std::clamp(static_cast<int>(position), 0, bandCount - 1);
        const int high = std::min(low + 1, bandCount - 1);
        const float fraction = position - static_cast<float>(low);
        float value = spectrum_[static_cast<std::size_t>(low)] * (1.0f - fraction) +
            spectrum_[static_cast<std::size_t>(high)] * fraction;
        float peak = spectrumPeaks_[static_cast<std::size_t>(low)] * (1.0f - fraction) +
            spectrumPeaks_[static_cast<std::size_t>(high)] * fraction;
        // 低频抖动，避免顶部轮廓过于死板。
        const float jitter = 0.97f + 0.06f * VisualHash(x / 3, seed);
        value = std::clamp(value * jitter, 0.0f, 1.0f);
        peak = std::clamp(peak * jitter, 0.0f, 1.0f);
        // 提高动态范围，让响亮的频带能顶到渐变的红/粉区域。
        value = std::pow(value, 0.82f) * 1.45f;
        peak = std::pow(peak, 0.82f) * 1.45f;
        values[static_cast<std::size_t>(x)] = value;
        peaks[static_cast<std::size_t>(x)] = peak;
        frameMax = std::max(frameMax, std::max(value, peak));
    }
    // 整帧自适应缩放：最高点压到 96%，顶部留出空余，
    // 这样响亮的峰值不会被上限削平，始终保留起伏轮廓。
    const float normalization = frameMax > 0.96f ? (0.96f / frameMax) : 1.0f;
    const int maxHeight = std::max(1, static_cast<int>(h * 0.9f));
    for (int x = 0; x < w; ++x) {
        const float value = std::min(values[static_cast<std::size_t>(x)] * normalization, 1.0f);
        const float peak = std::min(peaks[static_cast<std::size_t>(x)] * normalization, 1.0f);
        const int columnHeight = std::clamp(static_cast<int>(std::lround(value * maxHeight)), 0, maxHeight);
        const int peakOffset = std::clamp(static_cast<int>(std::lround(peak * maxHeight)), 0, maxHeight);
        const int peakRow = h - 1 - peakOffset;
        const std::size_t column = static_cast<std::size_t>(x);
        for (int y = h - columnHeight; y < h; ++y) {
            // 只画频谱带，背景保持透明，让播放器底色透出来。
            pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + column] =
                rowColor[static_cast<std::size_t>(y)] | 0xFF000000u;
        }
        if (peak > value + 0.02f && peakRow < h - columnHeight) {
            pixels[static_cast<std::size_t>(peakRow) * static_cast<std::size_t>(w) + column] =
                0xFFFFFFFFu;
        }
    }
    BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    AlphaBlend(dc, area.left, area.top, w, h, visualDc_, 0, 0, w, h, blend);
}

// 示波显示：真实时域波形 + 逐渐变暗的青色残影。
void MainWindow::DrawOscilloscope(HDC dc, const RECT& area) {
    const int w = Width(area);
    const int h = Height(area);
    if (w <= 0 || h <= 0) {
        return;
    }
    if (scopeTraceCount_ <= 0) {
        return;
    }

    const bool themed = skin_.IsLoaded();
    const SkinManager::Palette& skinPalette = skin_.CurrentPalette();
    const COLORREF scopeBase = themed ? skinPalette.accentDim : RGB(0, 150, 90);
    const COLORREF scopeBright = themed
        ? ShadeColor(skinPalette.accent, 0.3) : RGB(80, 255, 200);
    const int mid = area.top + h / 2;
    const int amplitude = std::max(1, static_cast<int>(h * 0.44f * 1.7f));
    std::vector<POINT> points(static_cast<std::size_t>(ScopePointCount));
    for (int traceIndex = 0; traceIndex < scopeTraceCount_; ++traceIndex) {
        const int index = (scopeTraceNext_ - scopeTraceCount_ + traceIndex + ScopeTraceCount) % ScopeTraceCount;
        const auto& trace = scopeTraces_[static_cast<std::size_t>(index)];
        // 越新的波形越亮，叠加出荧光残影。
        const float strength = 0.25f + 0.75f *
            static_cast<float>(traceIndex + 1) / static_cast<float>(scopeTraceCount_);
        // 皮肤模式：残影亮度在 accentDim→高亮 accent 之间插值；经典界面保留青绿荧光。
        const COLORREF color = themed
            ? BlendColors(scopeBase, scopeBright, strength)
            : RGB(
                static_cast<int>(80.0f * strength * strength),
                static_cast<int>(25.0f + 230.0f * strength),
                static_cast<int>(35.0f + 220.0f * strength));
        for (int i = 0; i < ScopePointCount; ++i) {
            // ScopePointCount 是编译期常量 128，必然大于 1，无需再判断除零。
            const int x = area.left + i * (w - 1) / (ScopePointCount - 1);
            const long long rawY = static_cast<long long>(mid) -
                static_cast<long long>(std::lround(trace[static_cast<std::size_t>(i)] * amplitude));
            const int y = std::clamp(static_cast<int>(rawY),
                static_cast<int>(area.top), static_cast<int>(area.bottom) - 1);
            points[static_cast<std::size_t>(i)] = POINT{ x, y };
        }
        const HPEN pen = CreatePen(PS_SOLID, 1, color);
        const HGDIOBJ oldPen = SelectObject(dc, pen);
        Polyline(dc, points.data(), static_cast<int>(points.size()));
        SelectObject(dc, oldPen);
        DeleteObject(pen);
    }
}

SkinLayoutSpec MainWindow::CurrentSkinLayout() const {
    // 统一采用精致横版：所有皮肤无论 skin.ini 的 Layout 为何值，都使用同一套
    // 270x168 经典布局。皮肤之间只以配色与材质区分，窗口造型保持一致。
    // 其它款式工厂（MakeWideLayout 等）保留在文件中以备将来启用。
    return MakeClassicLayout();
}

void MainWindow::SkinWindowSize(int& width, int& height) const {
    const SkinLayoutSpec spec = CurrentSkinLayout();
    width = miniMode_ ? spec.miniWidth : spec.width;
    height = miniMode_ ? spec.miniHeight : spec.height;
}

void MainWindow::LayoutSkin() {
    RECT client{};
    GetClientRect(hwnd_, &client);
    const SkinLayoutSpec spec = CurrentSkinLayout();
    const auto rect = [this](int left, int top, int right, int bottom) {
        return RECT{ ui::Scale(left, dpi_), ui::Scale(top, dpi_), ui::Scale(right, dpi_), ui::Scale(bottom, dpi_) };
    };
    const auto place = [this](HWND control, int left, int top, int right, int bottom, bool visible = true) {
        ShowWindow(control, visible ? SW_SHOW : SW_HIDE);
        if (visible) {
            RECT bounds{ ui::Scale(left, dpi_), ui::Scale(top, dpi_), ui::Scale(right, dpi_), ui::Scale(bottom, dpi_) };
            MoveWindow(control, bounds.left, bounds.top, Width(bounds), Height(bounds), FALSE);
        }
    };
    ShowWindow(pinButton_, SW_HIDE);
    ShowWindow(removeButton_, SW_HIDE);
    ShowWindow(clearButton_, SW_HIDE);
    ShowWindow(modeCombo_, SW_HIDE);

    const auto placeRect = [&](HWND control, const RECT& r, bool visible = true) {
        place(control, r.left, r.top, r.right, r.bottom, visible);
    };
    if (miniMode_) {
        titleRect_ = { 0, 0, client.right, client.bottom };
        screenRect_ = {};
        bottomRect_ = {};
        place(logoButton_, 0, 0, 0, 0, false);
        place(pinButton_, 0, 0, 0, 0, false);
        place(addFilesButton_, 0, 0, 0, 0, false);
        place(addFolderButton_, 0, 0, 0, 0, false);
        place(listButton_, 0, 0, 0, 0, false);
        place(equalizerButton_, 0, 0, 0, 0, false);
        place(seekSlider_, 0, 0, 0, 0, false);
        place(volumeSlider_, 0, 0, 0, 0, false);
        placeRect(playButton_, spec.mPlay);
        placeRect(stopButton_, spec.mStop);
        placeRect(previousButton_, spec.mPrev);
        placeRect(nextButton_, spec.mNext);
        placeRect(muteButton_, spec.mMute);
        minimizeIconRect_ = rect(spec.mMinimize.left, spec.mMinimize.top, spec.mMinimize.right, spec.mMinimize.bottom);
        closeIconRect_ = rect(spec.mClose.left, spec.mClose.top, spec.mClose.right, spec.mClose.bottom);
        place(minimizeButton_, 0, 0, 0, 0, false);
        placeRect(miniButton_, spec.mMiniButton);
        place(closeButton_, 0, 0, 0, 0, false);
        placeRect(lyricsButton_, spec.mLyricsButton);
    } else {
        titleRect_ = { 0, 0, client.right, ui::Scale(spec.titleHeight, dpi_) };
        screenRect_ = rect(spec.screen.left, spec.screen.top, spec.screen.right, spec.screen.bottom);
        bottomRect_ = { 0, ui::Scale(spec.screen.bottom, dpi_), client.right, client.bottom };
        place(logoButton_, 0, 0, 0, 0, false);
        placeRect(addFolderButton_, spec.addFolder);
        placeRect(lyricsButton_, spec.lyrics);
        placeRect(equalizerButton_, spec.equalizer);
        placeRect(listButton_, spec.list);
        minimizeIconRect_ = rect(spec.minimize.left, spec.minimize.top, spec.minimize.right, spec.minimize.bottom);
        closeIconRect_ = rect(spec.close.left, spec.close.top, spec.close.right, spec.close.bottom);
        place(minimizeButton_, 0, 0, 0, 0, false);
        placeRect(miniButton_, spec.miniMode);
        place(closeButton_, 0, 0, 0, 0, false);
        placeRect(seekSlider_, spec.seek);
        placeRect(playButton_, spec.play);
        placeRect(stopButton_, spec.stop);
        placeRect(previousButton_, spec.prev);
        placeRect(nextButton_, spec.next);
        placeRect(muteButton_, spec.mute);
        placeRect(volumeSlider_, spec.volume);
        place(addFilesButton_, 0, 0, 0, 0, false);
    }
    // 最小化/关闭图标的位置随款式与迷你模式变化，位置一变当前悬停即失效。
    HideTitleTooltip();
    UpdateTransportState();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::Layout() {
    if (hwnd_ == nullptr || seekSlider_ == nullptr) {
        return;
    }
    LayoutSkin();
}

void MainWindow::PaintSkinMainContent(HDC dc) {
    const auto rect = [this](int left, int top, int right, int bottom) {
        return RECT{ ui::Scale(left, dpi_), ui::Scale(top, dpi_), ui::Scale(right, dpi_), ui::Scale(bottom, dpi_) };
    };
    const SkinLayoutSpec spec = CurrentSkinLayout();
    const SkinManager::Palette& palette = skin_.CurrentPalette();
    RECT info = rect(spec.info.left, spec.info.top, spec.info.right, spec.info.bottom);
    const AudioTrack* currentTrack = playlist_.CurrentTrack();
    const std::wstring title = currentTrack ? currentTrack->DisplayName() : std::wstring(AppTitle);
    ui::DrawText(dc, title, normalFont_, info, palette.text,
        DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

    RECT visual = rect(spec.visual.left, spec.visual.top, spec.visual.right, spec.visual.bottom);
    const HBRUSH screenBrush = CreateSolidBrush(palette.screen);
    FillRect(dc, &visual, screenBrush);
    DeleteObject(screenBrush);

    // 有音频数据才画实时频谱；空闲时画精致待机波形，避免大片空洞黑块。
    float spectrumPeak = 0.0f;
    for (const float value : spectrum_) {
        spectrumPeak = std::max(spectrumPeak, value);
    }
    if (spectrumPeak > 0.001f) {
        DrawSpectrumVariant(dc, visual, true);
    } else {
        DrawIdleVisual(dc, visual, palette);
    }

    // 时间使用平滑的系统字体（不再用点阵 number.bmp），右侧对齐、垂直居中。
    const std::wstring time = ui::FormatTime(positionSeconds_);
    RECT timeBox = rect(spec.timeArea.left, spec.timeArea.top,
        spec.timeArea.right, spec.timeArea.bottom);
    ui::DrawText(dc, time, timeFont_, timeBox, palette.text,
        DT_RIGHT | DT_SINGLELINE | DT_VCENTER);

    // 剩余时间与状态文字跟随款式布局。
    RECT remaining = rect(spec.remaining.left, spec.remaining.top, spec.remaining.right, spec.remaining.bottom);
    const std::wstring remain = L"-" + ui::FormatTime(
        std::max(0.0, durationSeconds_ - positionSeconds_));
    ui::DrawText(dc, remain, smallFont_, remaining, palette.muted,
        DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
    RECT status = rect(spec.status.left, spec.status.top, spec.status.right, spec.status.bottom);
    const wchar_t* state = audio_ && audio_->IsPlaying() ? L"播放" : audio_ && audio_->IsPaused() ? L"暂停" : L"就绪";
    ui::DrawText(dc, state, smallFont_, status, palette.accent,
        DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
}

bool MainWindow::PaintSliderBackground(HWND parent, HDC target, HWND slider) {
    if (!skin_.IsLoaded() || parent == nullptr || slider == nullptr || target == nullptr) {
        return false;
    }
    RECT parentClient{};
    RECT sliderClient{};
    GetClientRect(parent, &parentClient);
    GetClientRect(slider, &sliderClient);
    if (parentClient.right <= 0 || parentClient.bottom <= 0 ||
        sliderClient.right <= 0 || sliderClient.bottom <= 0) {
        return false;
    }
    POINT origin{ 0, 0 };
    MapWindowPoints(slider, parent, &origin, 1);

    HDC memory = CreateCompatibleDC(target);
    if (memory == nullptr) {
        return false;
    }
    HBITMAP bitmap = CreateCompatibleBitmap(target, parentClient.right, parentClient.bottom);
    const HGDIOBJ oldBitmap = SelectObject(memory, bitmap);
    bool painted = false;
    if (parent == hwnd_) {
        painted = skin_.DrawBackground(miniMode_ ? L"mini_skin" : L"player_skin", memory, parentClient);
    } else if (parent == equalizerWindow_) {
        painted = skin_.DrawBackground(L"equalizer_skin", memory, parentClient);
    } else if (parent == playlistWindow_) {
        painted = skin_.DrawRegion(L"playlist_skin", memory, parentClient, RECT{ 0, 0, 270, 80 });
    }
    if (painted) {
        BitBlt(target, 0, 0, sliderClient.right, sliderClient.bottom,
            memory, origin.x, origin.y, SRCCOPY);
    }
    SelectObject(memory, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(memory);
    return painted;
}

void MainWindow::Paint() {
    PAINTSTRUCT paint{};
    HDC target = BeginPaint(hwnd_, &paint);
    RECT client{};
    GetClientRect(hwnd_, &client);
    if (client.right <= 0 || client.bottom <= 0) {
        EndPaint(hwnd_, &paint);
        return;
    }

    HDC dc = CreateCompatibleDC(target);
    HBITMAP bitmap = CreateCompatibleBitmap(target, client.right, client.bottom);
    const HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
    const bool usingSkin = skin_.IsLoaded();
    const SkinManager::Palette& palette = skin_.CurrentPalette();
    const SkinLayoutSpec paintSpec = CurrentSkinLayout();
    if (usingSkin) {
        skin_.DrawBackground(miniMode_ ? L"mini_skin" : L"player_skin", dc, client);
    } else {
        ui::FillGradient(dc, client, ChromeColor, ChromeColor, true);
        ui::FillGradient(dc, titleRect_, ChromeColor, ChromeColor, false);
    }
    if (icon_ != nullptr) {
        const int iconSize = ui::Scale(16, dpi_);
        const int iconX = usingSkin ? (miniMode_ ? 2 : 6) : (miniMode_ ? 3 : 8);
        DrawIconEx(dc, titleRect_.left + ui::Scale(iconX, dpi_),
            titleRect_.top + ui::Scale(4, dpi_), icon_, iconSize, iconSize,
            0, nullptr, DI_NORMAL);
    }
    if (!miniMode_) {
        const HGDIOBJ oldFont = SelectObject(dc, boldFont_);
        SIZE textSize{};
        GetTextExtentPoint32W(dc, L"开锁哥", 3, &textSize);
        SelectObject(dc, oldFont);
        const int textY = titleRect_.top + (Height(titleRect_) - textSize.cy) / 2;
        const int brandLeft = usingSkin ? paintSpec.brand.left : 32;
        const int brandRight = usingSkin ? paintSpec.brand.right : 127;
        RECT brand{ titleRect_.left + ui::Scale(brandLeft, dpi_), textY,
            titleRect_.left + ui::Scale(brandRight, dpi_), textY + textSize.cy };
        ui::DrawText(dc, L"开锁哥", boldFont_, brand,
            usingSkin ? palette.text : RGB(220, 237, 249),
            DT_LEFT | DT_SINGLELINE | DT_TOP | DT_END_ELLIPSIS);
    }
    const COLORREF functionIconColor = usingSkin ? palette.muted : TitleIconColor;
    // 最小化/关闭与其他标题栏图标统一走位图绘制（颜色、形状一致）。
    // 这两枚图标画在主窗口上而非独立按钮，故在这里复用同一套 asset 位图；
    // 位图不可用时才回退到 GDI 线条。
    const UINT titleIconIds[] = { IDC_MINIMIZE_BUTTON, IDC_CLOSE_BUTTON };
    const RECT* titleIconRects[] = { &minimizeIconRect_, &closeIconRect_ };
    const wchar_t* titleIconAssets[] = {
        miniMode_ ? L"mini_minimize" : L"minimize",
        miniMode_ ? L"mini_exit" : L"exit"
    };
    for (int i = 0; i < 2; ++i) {
        bool painted = false;
        // 迷你模式下不用位图，统一按主题色绘制线条，避免与默认主题配色不一致。
        if (!miniMode_) {
            if (usingSkin) {
                painted = skin_.DrawFrame(titleIconAssets[i], dc, *titleIconRects[i], 0);
            } else if (classicIcons_.HasIcon(titleIconAssets[i])) {
                painted = classicIcons_.DrawFrame(titleIconAssets[i], dc, *titleIconRects[i], 0);
            }
        }
        if (!painted) {
            DrawFunctionIcon(dc, *titleIconRects[i], titleIconIds[i], functionIconColor);
        }
    }
    if (miniMode_ && !usingSkin && Width(titleRect_) >= ui::Scale(400, dpi_)) {
        RECT titleText{ titleRect_.left + ui::Scale(170, dpi_), titleRect_.top,
            titleRect_.right - ui::Scale(132, dpi_), titleRect_.bottom };
        const std::wstring titleContent = playlist_.CurrentTrack()
            ? playlist_.CurrentTrack()->DisplayName() : AppTitle;
        ui::DrawText(dc, titleContent, smallFont_, titleText, RGB(232, 245, 255),
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }

    if (miniMode_) {
        const int visL = usingSkin ? paintSpec.mVisual.left : 133;
        const int visT = usingSkin ? paintSpec.mVisual.top : 2;
        const int visR = usingSkin ? paintSpec.mVisual.right : 173;
        const int visB = usingSkin ? paintSpec.mVisual.bottom : 23;
        RECT visual{ ui::Scale(visL, dpi_), ui::Scale(visT, dpi_), ui::Scale(visR, dpi_), ui::Scale(visB, dpi_) };
        if (!usingSkin) {
            // 皮肤模式下直接用 mini_skin 的渐变背景，不再用 palette.screen 覆盖成黑块；
            // 频谱绘制本身是透明背景，能自然叠在皮肤上。经典模式保留纯色底。
            const HBRUSH background = CreateSolidBrush(ChromeColor);
            FillRect(dc, &visual, background);
            DeleteObject(background);
        }
        DrawSpectrumVariant(dc, visual, usingSkin);
        BitBlt(target, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
        SelectObject(dc, oldBitmap);
        DeleteObject(bitmap);
        DeleteDC(dc);
        EndPaint(hwnd_, &paint);
        return;
    }

    if (usingSkin) {
        PaintSkinMainContent(dc);
        BitBlt(target, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
        SelectObject(dc, oldBitmap);
        DeleteObject(bitmap);
        DeleteDC(dc);
        EndPaint(hwnd_, &paint);
        return;
    }

    const bool loaded = audio_ && audio_->IsLoaded();
    const bool playing = loaded && audio_->IsPlaying();
    const bool paused = loaded && audio_->IsPaused();
    const std::wstring playState = playing ? L"● 播放" : paused ? L"Ⅱ 暂停" : loaded ? L"■ 停止" : L"● 就绪";

    const COLORREF screenColor = usingSkin ? RGB(0, 0, 0) : RGB(5, 24, 43);
    ui::FillGradient(dc, screenRect_, screenColor, screenColor, true);
    if (!usingSkin) {
        ui::FillGradient(dc, bottomRect_, ChromeColor, ChromeColor, true);
    }

    HPEN borderPen = CreatePen(PS_SOLID, 1, RGB(80, 125, 161));
    HGDIOBJ oldPen = SelectObject(dc, borderPen);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
    Rectangle(dc, screenRect_.left, screenRect_.top, screenRect_.right, screenRect_.bottom);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(borderPen);

    RECT timeRect{ screenRect_.left + ui::Scale(166, dpi_), screenRect_.top + ui::Scale(1, dpi_),
        screenRect_.right - ui::Scale(3, dpi_), screenRect_.top + ui::Scale(35, dpi_) };
    ui::DrawText(dc, ui::FormatTime(positionSeconds_), timeFont_, timeRect, RGB(102, 220, 255),
        DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    RECT totalRect{ timeRect.left, screenRect_.top + ui::Scale(32, dpi_),
        timeRect.right, screenRect_.top + ui::Scale(45, dpi_) };
    ui::DrawText(dc, L"-" + ui::FormatTime(std::max(0.0, durationSeconds_ - positionSeconds_)),
        monoFont_, totalRect, RGB(114, 160, 187), DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    RECT playStatusRect{ timeRect.left, screenRect_.top + ui::Scale(44, dpi_),
        timeRect.right, screenRect_.bottom - ui::Scale(11, dpi_) };
    ui::DrawText(dc, playState, smallFont_, playStatusRect, playing ? RGB(94, 235, 207) : RGB(126, 199, 230),
        DT_CENTER | DT_SINGLELINE | DT_VCENTER);

    RECT statusBackground{ screenRect_.left + ui::Scale(1, dpi_), screenRect_.bottom - ui::Scale(15, dpi_),
        screenRect_.right - ui::Scale(1, dpi_), screenRect_.bottom - ui::Scale(1, dpi_) };
    const HBRUSH statusBrush = CreateSolidBrush(screenColor);
    FillRect(dc, &statusBackground, statusBrush);
    DeleteObject(statusBrush);
    RECT statusTextRect{ screenRect_.left + ui::Scale(7, dpi_), screenRect_.bottom - ui::Scale(14, dpi_),
        screenRect_.right - ui::Scale(7, dpi_), screenRect_.bottom - ui::Scale(2, dpi_) };
    ui::DrawText(dc, statusText_, smallFont_, statusTextRect, RGB(166, 218, 239),
        DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

    RECT spectrumRect{ screenRect_.left + ui::Scale(4, dpi_), screenRect_.top + ui::Scale(4, dpi_),
        screenRect_.left + ui::Scale(160, dpi_), screenRect_.bottom - ui::Scale(21, dpi_) };
    DrawSpectrumVariant(dc, spectrumRect, usingSkin);

    BitBlt(target, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(hwnd_, &paint);
}

bool MainWindow::DrawFunctionIcon(HDC dc, const RECT& rect, UINT id, COLORREF color) {
    switch (id) {
    case IDC_ADD_FILES_BUTTON:
    case IDC_ADD_FOLDER_BUTTON:
    case IDC_LYRICS_BUTTON:
    case IDC_LIST_BUTTON:
    case IDC_EQUALIZER_BUTTON:
    case IDC_MUTE_BUTTON:
    case IDC_MINIMIZE_BUTTON:
    case IDC_MINI_BUTTON:
    case IDC_CLOSE_BUTTON:
        break;
    default:
        return false;
    }

    const auto x = [&rect](int value) { return rect.left + value * Width(rect) / 16; };
    const auto y = [&rect](int value) { return rect.top + value * Height(rect) / 16; };
    HPEN pen = CreatePen(PS_SOLID, std::max(1, ui::Scale(1, dpi_)), color);
    HBRUSH brush = CreateSolidBrush(color);
    const HGDIOBJ oldPen = SelectObject(dc, pen);
    const HGDIOBJ oldBrush = SelectObject(dc, brush);
    const auto line = [&](int x1, int y1, int x2, int y2) {
        MoveToEx(dc, x(x1), y(y1), nullptr);
        LineTo(dc, x(x2), y(y2));
    };

    switch (id) {
    case IDC_ADD_FILES_BUTTON: {
        POINT document[] = { { x(4), y(2) }, { x(12), y(2) }, { x(12), y(14) },
            { x(4), y(14) }, { x(4), y(2) } };
        Polyline(dc, document, 5);
        line(8, 5, 8, 11);
        line(5, 8, 11, 8);
        break;
    }
    case IDC_ADD_FOLDER_BUTTON: {
        POINT folder[] = { { x(2), y(5) }, { x(6), y(5) }, { x(8), y(7) }, { x(14), y(7) },
            { x(14), y(14) }, { x(2), y(14) } };
        Polygon(dc, folder, 6);
        break;
    }
    case IDC_LYRICS_BUTTON:
        line(10, 2, 10, 11);
        line(10, 2, 14, 4);
        Ellipse(dc, x(5), y(10), x(11), y(14));
        break;
    case IDC_LIST_BUTTON:
        for (int row = 0; row < 3; ++row) {
            const int top = 4 + row * 4;
            line(6, top, 14, top);
            Rectangle(dc, x(2), y(top - 1), x(4), y(top + 1));
        }
        break;
    case IDC_EQUALIZER_BUTTON:
        line(4, 2, 4, 14);
        line(8, 2, 8, 14);
        line(12, 2, 12, 14);
        Rectangle(dc, x(2), y(4), x(6), y(6));
        Rectangle(dc, x(6), y(9), x(10), y(11));
        Rectangle(dc, x(10), y(6), x(14), y(8));
        break;
    case IDC_MUTE_BUTTON: {
        POINT speaker[] = { { x(2), y(6) }, { x(5), y(6) }, { x(9), y(2) },
            { x(9), y(14) }, { x(5), y(10) }, { x(2), y(10) } };
        Polygon(dc, speaker, 6);
        if (settings_.isMuted) {
            // 静音：加粗叉号，配合暖红色前景。
            line(10, 4, 15, 12);
            line(15, 4, 10, 12);
        } else {
            // 非静音：一道完整的声波弧线，和叉号形状明显不同。
            // 之前画两道弧，外弧只画了上半段显得缺一块，这里改为一条完整对称的弧。
            line(11, 4, 14, 7);
            line(14, 7, 14, 9);
            line(14, 9, 11, 12);
        }
        break;
    }
    case IDC_MINIMIZE_BUTTON:
        line(3, 8, 13, 8);
        break;
    case IDC_MINI_BUTTON: {
        POINT frame[] = { { x(4), y(4) }, { x(12), y(4) }, { x(12), y(12) },
            { x(4), y(12) }, { x(4), y(4) } };
        Polyline(dc, frame, 5);
        break;
    }
    case IDC_CLOSE_BUTTON:
        line(4, 4, 12, 12);
        line(12, 4, 4, 12);
        break;
    default:
        break;
    }

    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(brush);
    DeleteObject(pen);
    return true;
}

// 按钮是带 alpha 的独立透明图片，透明部分必须显示它下方的皮肤背景。
// 按钮是子窗口，无法从父窗口 DC 复制（会拿到系统黑/白底），因此按按钮在
// 父窗口客户区的位置，从同一张皮肤背景图上取对应区域，和父窗口的整图拉伸等价。
bool MainWindow::PaintButtonSkinBackground(HDC dc, HWND button, const RECT& target) {
    const HWND parent = GetParent(button);
    if (parent == nullptr) {
        return false;
    }
    const wchar_t* skin = nullptr;
    int sourceWidth = 0;
    int sourceHeight = 0;
    if (parent == hwnd_) {
        skin = miniMode_ ? L"mini_skin" : L"player_skin";
        const SkinLayoutSpec spec = CurrentSkinLayout();
        sourceWidth = miniMode_ ? spec.miniWidth : spec.width;
        sourceHeight = miniMode_ ? spec.miniHeight : spec.height;
    } else if (parent == equalizerWindow_) {
        skin = L"equalizer_skin";
        sourceWidth = 270;
        sourceHeight = 168;
    } else if (parent == playlistWindow_) {
        skin = L"playlist_skin";
        sourceWidth = 270;
        sourceHeight = 51;
    } else if (parent == lyricsWindow_) {
        skin = L"lyric_skin";
        sourceWidth = 270;
        sourceHeight = 80;
    }
    if (skin == nullptr) {
        return false;
    }

    RECT parentClient{};
    GetClientRect(parent, &parentClient);
    const int clientWidth = parentClient.right - parentClient.left;
    const int clientHeight = parentClient.bottom - parentClient.top;
    if (clientWidth <= 0 || clientHeight <= 0) {
        return false;
    }
    RECT buttonRect{};
    if (!GetWindowRect(button, &buttonRect)) {
        return false;
    }
    MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&buttonRect), 2);

    const auto mapX = [&](int value) -> int {
        return std::clamp(value * sourceWidth / clientWidth, 0, sourceWidth - 1);
    };
    const auto mapY = [&](int value) -> int {
        return std::clamp(value * sourceHeight / clientHeight, 0, sourceHeight - 1);
    };
    RECT source{ mapX(buttonRect.left), mapY(buttonRect.top),
        mapX(buttonRect.right), mapY(buttonRect.bottom) };
    if (source.right <= source.left) {
        source.right = std::min(static_cast<int>(source.left) + 1, sourceWidth);
    }
    if (source.bottom <= source.top) {
        source.bottom = std::min(static_cast<int>(source.top) + 1, sourceHeight);
    }
    return skin_.DrawRegion(skin, dc, target, source);
}

void MainWindow::DrawButton(const DRAWITEMSTRUCT& item) {
    const int length = GetWindowTextLengthW(item.hwndItem);
    std::wstring text(length + 1, L'\0');
    GetWindowTextW(item.hwndItem, text.data(), length + 1);
    text.resize(length);

    POINT cursor{};
    GetCursorPos(&cursor);
    ScreenToClient(item.hwndItem, &cursor);
    RECT client{};
    GetClientRect(item.hwndItem, &client);
    const bool hot = PtInRect(&client, cursor) != FALSE;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const bool titleButton = item.CtlID == IDC_PIN_BUTTON || item.CtlID == IDC_MINI_BUTTON ||
        item.CtlID == IDC_MINIMIZE_BUTTON || item.CtlID == IDC_CLOSE_BUTTON || item.CtlID == IDC_LOGO_BUTTON;

    // 按钮图标与皮肤模式共用的资源名映射。经典界面复用同一套圆角图标位图，
    // 因此外观（形状、尺寸）与其他皮肤完全一致。
    const wchar_t* asset = nullptr;
    if (item.CtlID != IDC_LOGO_BUTTON) {
        const bool playing = audio_ && audio_->IsPlaying();
        if (miniMode_) {
            switch (item.CtlID) {
            case IDC_PLAY_BUTTON: asset = playing ? L"mini_pause" : L"mini_play"; break;
            case IDC_STOP_BUTTON: asset = L"mini_stop"; break;
            case IDC_PREVIOUS_BUTTON: asset = L"mini_prev"; break;
            case IDC_NEXT_BUTTON: asset = L"mini_next"; break;
            case IDC_MUTE_BUTTON: asset = settings_.isMuted ? L"mini_muted" : L"mini_mute"; break;
            case IDC_MINIMIZE_BUTTON: asset = L"mini_minimize"; break;
            case IDC_MINI_BUTTON: asset = L"mini_normal"; break;
            case IDC_CLOSE_BUTTON: asset = L"mini_exit"; break;
            case IDC_LYRICS_BUTTON: asset = L"mini_lyric"; break;
            default: break;
            }
        } else {
            switch (item.CtlID) {
            case IDC_PLAY_BUTTON: asset = playing ? L"pause" : L"play"; break;
            case IDC_STOP_BUTTON: asset = L"stop"; break;
            case IDC_PREVIOUS_BUTTON: asset = L"prev"; break;
            case IDC_NEXT_BUTTON: asset = L"next"; break;
            case IDC_MUTE_BUTTON: asset = settings_.isMuted ? L"muted" : L"mute"; break;
            case IDC_ADD_FILES_BUTTON: asset = L"open"; break;
            case IDC_ADD_FOLDER_BUTTON: asset = L"browser"; break;
            case IDC_LYRICS_BUTTON: asset = L"lyric"; break;
            case IDC_EQUALIZER_BUTTON: asset = L"equalizer"; break;
            case IDC_LIST_BUTTON: asset = L"playlist"; break;
            case IDC_MINIMIZE_BUTTON: asset = L"minimize"; break;
            case IDC_MINI_BUTTON: asset = L"minimode"; break;
            case IDC_CLOSE_BUTTON: asset = L"exit"; break;
            default: break;
            }
        }
    }
    const int frame = disabled ? 3 : pressed ? 2 : hot ? 1 : 0;
    // 迷你模式统一改用矢量图标，避免皮肤位图缺失时出现字符方块或彩色 emoji。
    if (!miniMode_ && skin_.IsLoaded() && asset != nullptr) {
        const bool inTitleBar = miniMode_ || titleButton ||
            item.CtlID == IDC_ADD_FOLDER_BUTTON || item.CtlID == IDC_LYRICS_BUTTON ||
            item.CtlID == IDC_EQUALIZER_BUTTON || item.CtlID == IDC_LIST_BUTTON;
        const SkinManager::Palette& palette = skin_.CurrentPalette();
        // 先铺上按钮下方的皮肤背景；按钮位图是 alpha 透明的，透明区会露出它。
        if (!PaintButtonSkinBackground(item.hDC, item.hwndItem, item.rcItem)) {
            ui::FillGradient(item.hDC, item.rcItem,
                inTitleBar ? palette.titleTop : palette.bodyTop,
                inTitleBar ? palette.titleBottom : palette.bodyBottom, true);
        }
        if (skin_.DrawFrame(asset, item.hDC, item.rcItem, frame)) {
            return;
        }
    } else if (!miniMode_ && !skin_.IsLoaded() && asset != nullptr && classicIcons_.HasIcon(asset)) {
        // 经典界面：背景保持经典深色，图标改用的同款圆角位图。
        ui::FillGradient(item.hDC, item.rcItem, ChromeColor, ChromeColor, true);
        if (classicIcons_.DrawFrame(asset, item.hDC, item.rcItem, frame)) {
            return;
        }
    }

    if (skin_.IsLoaded() && (item.CtlID == IDC_EQUALIZER_ENABLED || item.CtlID == IDC_EQUALIZER_RESET)) {
        const bool enabledButton = item.CtlID == IDC_EQUALIZER_ENABLED;
        const SkinManager::Palette& palette = skin_.CurrentPalette();
        if (!PaintButtonSkinBackground(item.hDC, item.hwndItem, item.rcItem)) {
            ui::FillGradient(item.hDC, item.rcItem, palette.bodyTop, palette.bodyBottom, true);
        }
        // 与普通按钮取同一组状态帧，仅“均衡器已启用”时强制显示按下帧。
        int eqFrame = frame;
        if (enabledButton && settings_.equalizerEnabled) {
            eqFrame = 2;
        }
        if (skin_.DrawFrame(enabledButton ? L"eq_enabled" : L"eq_reset", item.hDC, item.rcItem, eqFrame)) {
            return;
        }
    }

    if (skin_.IsLoaded() && item.CtlID == IDC_LOGO_BUTTON) {
        ui::FillGradient(item.hDC, item.rcItem, hot ? RGB(128, 179, 223) : RGB(106, 157, 207),
            hot ? RGB(88, 139, 196) : RGB(74, 123, 181), true);
        ui::DrawText(item.hDC, text, boldFont_, item.rcItem, RGB(255, 255, 255),
            DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        return;
    }

    if (item.CtlID == IDC_EQUALIZER_ENABLED) {
        ui::FillGradient(item.hDC, item.rcItem, ChromeColor, ChromeColor, true);
        if (Width(item.rcItem) <= ui::Scale(20, dpi_)) {
            HPEN border = CreatePen(PS_SOLID, 1, RGB(102, 174, 208));
            const HGDIOBJ oldPen = SelectObject(item.hDC, border);
            const HGDIOBJ oldBrush = SelectObject(item.hDC, GetStockObject(HOLLOW_BRUSH));
            Rectangle(item.hDC, item.rcItem.left, item.rcItem.top, item.rcItem.right, item.rcItem.bottom);
            SelectObject(item.hDC, oldBrush);
            SelectObject(item.hDC, oldPen);
            DeleteObject(border);
            if (settings_.equalizerEnabled) {
                ui::DrawText(item.hDC, L"✓", smallFont_, item.rcItem, RGB(240, 253, 255),
                    DT_CENTER | DT_SINGLELINE | DT_VCENTER);
            }
            return;
        }
        RECT check{ item.rcItem.left + ui::Scale(8, dpi_),
            item.rcItem.top + (Height(item.rcItem) - ui::Scale(15, dpi_)) / 2,
            item.rcItem.left + ui::Scale(23, dpi_), 0 };
        check.bottom = check.top + ui::Scale(15, dpi_);
        const SkinManager::Palette& palette = skin_.CurrentPalette();
        const HBRUSH checkBrush = CreateSolidBrush(settings_.equalizerEnabled
            ? (skin_.IsLoaded() ? palette.accent : RGB(40, 178, 218))
            : (skin_.IsLoaded() ? palette.background : RGB(8, 30, 48)));
        FillRect(item.hDC, &check, checkBrush);
        DeleteObject(checkBrush);
        HPEN checkPen = CreatePen(PS_SOLID, 1,
            skin_.IsLoaded() ? skin_.CurrentPalette().border : RGB(102, 174, 208));
        const HGDIOBJ oldPen = SelectObject(item.hDC, checkPen);
        const HGDIOBJ oldBrush = SelectObject(item.hDC, GetStockObject(HOLLOW_BRUSH));
        Rectangle(item.hDC, check.left, check.top, check.right, check.bottom);
        SelectObject(item.hDC, oldBrush);
        SelectObject(item.hDC, oldPen);
        DeleteObject(checkPen);
        if (settings_.equalizerEnabled) {
            ui::DrawText(item.hDC, L"✓", smallFont_, check,
                skin_.IsLoaded() ? skin_.CurrentPalette().text : RGB(240, 253, 255),
                DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        }
        RECT label{ check.right + ui::Scale(7, dpi_), item.rcItem.top,
            item.rcItem.right - ui::Scale(4, dpi_), item.rcItem.bottom };
        ui::DrawText(item.hDC, text, normalFont_, label,
            skin_.IsLoaded() ? skin_.CurrentPalette().text : RGB(220, 239, 250),
            DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        return;
    }

    COLORREF foreground = titleButton ? TitleIconColor : RGB(102, 220, 255);
    if (skin_.IsLoaded()) {
        const SkinManager::Palette& palette = skin_.CurrentPalette();
        foreground = (titleButton || miniMode_) ? palette.muted : palette.accent;
        if (item.CtlID == IDC_PIN_BUTTON && settings_.alwaysOnTop) {
            foreground = palette.accent;
        }
    }
    // 经典界面下静音用暖红色，非静音保持青色，配合图标形状一眼可分。
    if (item.CtlID == IDC_MUTE_BUTTON && settings_.isMuted) {
        foreground = RGB(255, 128, 120);
    }
    if (disabled) {
        foreground = RGB(112, 137, 153);
    }

    const bool transportButton = item.CtlID == IDC_PREVIOUS_BUTTON || item.CtlID == IDC_PLAY_BUTTON ||
        item.CtlID == IDC_STOP_BUTTON || item.CtlID == IDC_NEXT_BUTTON;
    if (miniMode_ && skin_.IsLoaded()) {
        // 迷你条上的按钮背景直接取皮肤底图，图标叠在上面，不出现深色方块。
        const SkinManager::Palette& palette = skin_.CurrentPalette();
        if (!PaintButtonSkinBackground(item.hDC, item.hwndItem, item.rcItem)) {
            ui::FillGradient(item.hDC, item.rcItem, palette.titleTop, palette.titleBottom, true);
        }
    } else {
        const HBRUSH transparentBackground = CreateSolidBrush(ChromeColor);
        FillRect(item.hDC, &item.rcItem, transparentBackground);
        DeleteObject(transparentBackground);
    }
    RECT textRect = item.rcItem;
    if (transportButton) {
        const int centerX = (textRect.left + textRect.right) / 2;
        const int centerY = (textRect.top + textRect.bottom) / 2;
        const int radius = std::max(ui::Scale(5, dpi_), Height(textRect) / 4);
        HPEN iconPen = CreatePen(PS_SOLID, ui::Scale(2, dpi_), foreground);
        HBRUSH iconBrush = CreateSolidBrush(foreground);
        HGDIOBJ previousPen = SelectObject(item.hDC, iconPen);
        HGDIOBJ previousBrush = SelectObject(item.hDC, iconBrush);
        if (item.CtlID == IDC_STOP_BUTTON) {
            Rectangle(item.hDC, centerX - radius + 1, centerY - radius + 1,
                centerX + radius, centerY + radius);
        } else if (item.CtlID == IDC_PLAY_BUTTON && audio_ && audio_->IsPlaying()) {
            Rectangle(item.hDC, centerX - radius + 1, centerY - radius, centerX - 1, centerY + radius + 1);
            Rectangle(item.hDC, centerX + 2, centerY - radius, centerX + radius, centerY + radius + 1);
        } else if (item.CtlID == IDC_PREVIOUS_BUTTON || item.CtlID == IDC_NEXT_BUTTON) {
            const bool previous = item.CtlID == IDC_PREVIOUS_BUTTON;
            POINT triangle[3];
            if (previous) {
                triangle[0] = { centerX + radius, centerY - radius };
                triangle[1] = { centerX - radius + 2, centerY };
                triangle[2] = { centerX + radius, centerY + radius };
                Rectangle(item.hDC, centerX - radius, centerY - radius,
                    centerX - radius + ui::Scale(2, dpi_), centerY + radius + 1);
            } else {
                triangle[0] = { centerX - radius, centerY - radius };
                triangle[1] = { centerX + radius - 2, centerY };
                triangle[2] = { centerX - radius, centerY + radius };
                Rectangle(item.hDC, centerX + radius - ui::Scale(1, dpi_), centerY - radius,
                    centerX + radius + ui::Scale(1, dpi_), centerY + radius + 1);
            }
            Polygon(item.hDC, triangle, 3);
        } else {
            POINT triangle[3] = { { centerX - radius + 2, centerY - radius },
                { centerX + radius, centerY }, { centerX - radius + 2, centerY + radius } };
            Polygon(item.hDC, triangle, 3);
        }
        SelectObject(item.hDC, previousBrush);
        SelectObject(item.hDC, previousPen);
        DeleteObject(iconBrush);
        DeleteObject(iconPen);
    } else if (!DrawFunctionIcon(item.hDC, textRect, item.CtlID, foreground)) {
        // 迷你模式只用矢量图标，禁止字符回退，避免出现彩色 emoji 或方块占位。
        if (!miniMode_) {
            HFONT font = item.CtlID == IDC_PLAY_BUTTON ? boldFont_ : normalFont_;
            ui::DrawText(item.hDC, text, font, textRect, foreground,
                DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        }
    }
}

void MainWindow::DrawListItem(const DRAWITEMSTRUCT& item) const {
    if (item.itemID == static_cast<UINT>(-1)) {
        return;
    }
    const auto id = static_cast<std::uint64_t>(item.itemData);
    const AudioTrack* track = playlist_.FindById(id);
    if (track == nullptr) {
        return;
    }

    const bool selected = (item.itemState & ODS_SELECTED) != 0;
    const bool current = id == playlist_.CurrentId();
    COLORREF background = selected ? RGB(30, 113, 178) : PanelColor;
    COLORREF foreground = selected ? RGB(255, 255, 255) : current ? RGB(126, 231, 255) : RGB(166, 218, 239);
    COLORREF secondary = selected ? RGB(207, 231, 246) : RGB(112, 137, 153);
    if (skin_.IsLoaded()) {
        const SkinManager::Palette& palette = skin_.CurrentPalette();
        background = selected ? palette.accentDim :
            item.itemID % 2 == 0 ? palette.background : LiftColor(palette.background, 14);
        foreground = current ? palette.accent : palette.text;
        secondary = selected ? palette.text : palette.muted;
    }
    // 搜索时高亮匹配项、淡化其它项（颜色跟随当前皮肤，不再硬编码旧青色）。
    if (!playlistSearch_.empty() && !selected) {
        const bool match = ContainsIgnoreCase(track->DisplayName(), playlistSearch_) ||
            ContainsIgnoreCase(track->filePath, playlistSearch_);
        if (skin_.IsLoaded()) {
            const SkinManager::Palette& palette = skin_.CurrentPalette();
            if (match) {
                background = LiftColor(palette.accentDim, 12);
                foreground = palette.text;
            } else {
                foreground = palette.muted;
                secondary = palette.muted;
            }
        } else {
            if (match) {
                background = RGB(20, 78, 96);
                foreground = RGB(196, 248, 255);
            } else {
                foreground = RGB(96, 118, 132);
                secondary = RGB(78, 96, 108);
            }
        }
    }
    const HBRUSH brush = CreateSolidBrush(background);
    FillRect(item.hDC, &item.rcItem, brush);
    DeleteObject(brush);

    RECT textRect = item.rcItem;
    if (current) {
        RECT accentMark = item.rcItem;
        accentMark.right = accentMark.left + ui::Scale(3, dpi_);
        const COLORREF markColor = skin_.IsLoaded()
            ? (selected ? skin_.CurrentPalette().text : skin_.CurrentPalette().accent)
            : (selected ? RGB(130, 226, 255) : RGB(30, 145, 207));
        const HBRUSH accentBrush = CreateSolidBrush(markColor);
        FillRect(item.hDC, &accentMark, accentBrush);
        DeleteObject(accentBrush);
    }

    const auto columns = PlaylistColumnRects();
    const auto cellRect = [&item, &columns](int column) {
        const RECT& source = columns[static_cast<std::size_t>(column)];
        return RECT{ item.rcItem.left + source.left, item.rcItem.top,
            item.rcItem.left + source.right, item.rcItem.bottom };
    };
    if (columns.size() == 5 && columns[0].right > columns[0].left) {
        wchar_t indexText[16];
        swprintf_s(indexText, L"%u", item.itemID + 1);
        RECT number = cellRect(0);
        number.left += ui::Scale(6, dpi_);
        ui::DrawText(item.hDC, indexText, monoFont_, number, secondary,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    }
    const UINT labelFormat = DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS;
    if (columns[1].right > columns[1].left) {
        const std::wstring title = track->metadataLoaded && !track->title.empty()
            ? track->title : track->DisplayName();
        RECT titleRect = cellRect(1);
        titleRect.left += ui::Scale(4, dpi_);
        ui::DrawText(item.hDC, title, normalFont_, titleRect, foreground, labelFormat);
    }
    if (columns[2].right > columns[2].left) {
        const std::wstring artist = track->artist.empty() ? L"未知歌手" : track->artist;
        RECT artistRect = cellRect(2);
        artistRect.left += ui::Scale(4, dpi_);
        ui::DrawText(item.hDC, artist, smallFont_, artistRect, secondary, labelFormat);
    }
    if (columns[3].right > columns[3].left) {
        const std::wstring album = track->album.empty() ? L"未知专辑" : track->album;
        RECT albumRect = cellRect(3);
        albumRect.left += ui::Scale(4, dpi_);
        ui::DrawText(item.hDC, album, smallFont_, albumRect, secondary, labelFormat);
    }
    wchar_t durationText[24]{};
    if (track->durationSeconds > 0.0) {
        const int totalSeconds = static_cast<int>(track->durationSeconds + 0.5);
        const int hours = totalSeconds / 3600;
        const int minutes = (totalSeconds / 60) % 60;
        const int seconds = totalSeconds % 60;
        if (hours > 0) {
            swprintf_s(durationText, L"%d:%02d:%02d", hours, minutes, seconds);
        } else {
            swprintf_s(durationText, L"%02d:%02d", minutes, seconds);
        }
    } else {
        wcscpy_s(durationText, L"--:--");
    }
    if (columns[4].right > columns[4].left) {
        RECT durationRect = cellRect(4);
        durationRect.right -= ui::Scale(4, dpi_);
        ui::DrawText(item.hDC, durationText, monoFont_, durationRect, secondary,
            DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
    }
    if (playlistDragActive_ && playlistDragHoverIndex_ >= 0 &&
        static_cast<int>(item.itemID) == playlistDragHoverIndex_) {
        const COLORREF marker = skin_.IsLoaded() ? skin_.CurrentPalette().accent : TitleIconColor;
        HPEN pen = CreatePen(PS_SOLID, std::max(1, ui::Scale(2, dpi_)), marker);
        const HGDIOBJ oldPen = SelectObject(item.hDC, pen);
        MoveToEx(item.hDC, item.rcItem.left, item.rcItem.top, nullptr);
        LineTo(item.hDC, item.rcItem.right, item.rcItem.top);
        SelectObject(item.hDC, oldPen);
        DeleteObject(pen);
    }

}

void MainWindow::UpdateTransportState() {
    if (playlistBox_ == nullptr) {
        return;
    }
    const bool hasTracks = !playlist_.Tracks().empty();
    const bool loaded = audio_ && audio_->IsLoaded();
    const bool playing = loaded && audio_->IsPlaying();
    SetWindowTextW(playButton_, playing ? L"❚❚" : L"▶");
    SetWindowTextW(previousButton_, L"|◀");
    SetWindowTextW(stopButton_, L"■");
    SetWindowTextW(nextButton_, L"▶|");
    SetWindowTextW(pinButton_, settings_.alwaysOnTop ? L"◆" : L"◇");
    SetWindowTextW(miniButton_, miniMode_ ? L"❐" : L"▣");
    SetWindowTextW(muteButton_, settings_.isMuted ? L"∅" : L"♪");
    EnableWindow(playButton_, hasTracks || loaded);
    const bool hasQueue = loaded && !playbackQueue_.Tracks().empty();
    EnableWindow(previousButton_, hasTracks || hasQueue);
    EnableWindow(nextButton_, hasTracks || hasQueue);
    EnableWindow(stopButton_, loaded);
    EnableWindow(clearButton_, hasTracks);
    EnableWindow(removeButton_, !SelectedIds().empty());
    EnableWindow(seekSlider_, loaded && audio_->Duration() > 0.0);
    InvalidateRect(hwnd_, &titleRect_, FALSE);
    InvalidateRect(hwnd_, &screenRect_, FALSE);
    InvalidateRect(hwnd_, &bottomRect_, FALSE);
}

void MainWindow::RefreshPlaylist(bool selectCurrent) {
    if (playlistBox_ == nullptr) {
        return;
    }
    // 重建内容会重置滚动位置，先记下用户当前看到的顶部索引。
    const int previousTop = static_cast<int>(SendMessageW(playlistBox_, LB_GETTOPINDEX, 0, 0));
    const auto oldSelection = SelectedIds();
    SendMessageW(playlistBox_, WM_SETREDRAW, FALSE, 0);
    SendMessageW(playlistBox_, LB_RESETCONTENT, 0, 0);
    for (const AudioTrack& track : playlist_.Tracks()) {
        if (!playlistSearch_.empty() &&
            !ContainsIgnoreCase(track.DisplayName(), playlistSearch_) &&
            !ContainsIgnoreCase(track.filePath, playlistSearch_)) {
            continue;
        }
        const int index = static_cast<int>(SendMessageW(playlistBox_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"")));
        if (index >= 0) {
            SendMessageW(playlistBox_, LB_SETITEMDATA, index, static_cast<LPARAM>(track.id));
            const bool selected = selectCurrent ? track.id == playlist_.CurrentId() :
                std::find(oldSelection.begin(), oldSelection.end(), track.id) != oldSelection.end();
            if (selected) {
                SendMessageW(playlistBox_, LB_SETSEL, TRUE, index);
            }
        }
    }
    SendMessageW(playlistBox_, WM_SETREDRAW, TRUE, 0);
    if (selectCurrent) {
        // 双击播放后保持原有滚动位置，仅当当前曲目不在可视范围内时最小幅度滚动。
        // 重建列表时列表框会把选中项滚到可见区边缘，因此等本条消息处理完再恢复位置。
        int targetTop = previousTop;
        if (playlist_.CurrentTrack() != nullptr) {
            const std::uint64_t currentId = playlist_.CurrentId();
            const int count = static_cast<int>(SendMessageW(playlistBox_, LB_GETCOUNT, 0, 0));
            const int visible = (std::max)(1, PlaylistVisibleCount());
            for (int index = 0; index < count; ++index) {
                if (static_cast<std::uint64_t>(SendMessageW(playlistBox_, LB_GETITEMDATA, index, 0)) != currentId) {
                    continue;
                }
                if (index < previousTop) {
                    targetTop = index;
                } else if (index >= previousTop + visible) {
                    targetTop = index - visible + 1;
                }
                break;
            }
        }
        PostMessageW(hwnd_, WmAppRestorePlaylistScroll, static_cast<WPARAM>(targetTop), 0);
    }
    InvalidateRect(playlistBox_, nullptr, TRUE);
    UpdatePlaylistWindowTitle();
    UpdateTransportState();
}

void MainWindow::UpdateTrackDurations() {
    std::vector<std::wstring> missing;
    for (const AudioTrack& track : playlist_.Tracks()) {
        if (track.metadataLoaded) {
            continue;
        }
        const auto cached = metadataCache_.find(track.filePath);
        if (cached == metadataCache_.end()) {
            missing.push_back(track.filePath);
            continue;
        }
        const MediaMetadata& metadata = cached->second;
        playlist_.SetTrackMetadata(track.id, metadata.title, metadata.artist,
            metadata.album, metadata.durationSeconds);
    }
    // 一次性提交完整批次，避免工作线程在逐项入队期间误判队列已经读完。
    if (metadataWorker_ && !missing.empty()) {
        metadataWorker_->RequestBatch(missing);
    }
}

void MainWindow::LoadLyrics(const AudioTrack* track) {
    // 切换歌曲时退出歌词编辑，避免编辑内容与当前歌曲不一致。
    if (lyricsEditor_ != nullptr) {
        CloseLyricsEditor(false);
    }
    lyrics_ = track != nullptr ? LrcReader::LoadForTrack(track->filePath)
                               : std::vector<LrcLine>{};
    lastLyricIndex_ = -2;
    UpdateLyrics(0.0);
    // 歌词载入时按最长一句调整一次宽度（高度不变），之后不再随播放进度改变。
    AutoFitLyricsPanel();
    if (track != nullptr && lyrics_.empty()) {
        RequestOnlineLyrics(*track);
    }
}

void MainWindow::RequestOnlineLyrics(const AudioTrack& track) {
    if (!onlineLyricsWorker_ || !track.metadataLoaded || track.filePath.empty() || !lyrics_.empty()) {
        return;
    }
    onlineLyricsWorker_->Request(OnlineLyricsWorker::Task{
        track.id, track.filePath, track.title, track.artist, track.durationSeconds });
}

void MainWindow::UpdateLyrics(double position) {
    if (lyrics_.empty()) {
        if (lastLyricIndex_ != -1) {
            previousLyric_.clear();
            currentLyric_ = playlist_.CurrentTrack() ? L"未搜索到歌词" : L"添加本地音乐，开始聆听";
            nextLyric_ = playlist_.CurrentTrack() ? L"" : L"支持 MP3 / WAV / FLAC / WMA / M4A / AAC";
            lastLyricIndex_ = -1;
            InvalidateRect(hwnd_, &screenRect_, FALSE);
            if (lyricsWindow_ != nullptr) {
                InvalidateRect(lyricsWindow_, nullptr, FALSE);
            }
            SyncLyricsWindows();
        }
        return;
    }

    const int index = LrcReader::CurrentIndex(lyrics_, position);
    if (index == lastLyricIndex_) {
        return;
    }
    if (index < 0) {
        previousLyric_.clear();
        currentLyric_ = lyrics_.front().text;
        nextLyric_ = lyrics_.size() > 1 ? lyrics_[1].text : L"";
    } else {
        previousLyric_ = index > 0 ? lyrics_[index - 1].text : L"";
        currentLyric_ = lyrics_[index].text;
        nextLyric_ = static_cast<size_t>(index + 1) < lyrics_.size() ? lyrics_[index + 1].text : L"";
    }
    lastLyricIndex_ = index;
    InvalidateRect(hwnd_, &screenRect_, FALSE);
    if (lyricsWindow_ != nullptr) {
        InvalidateRect(lyricsWindow_, nullptr, FALSE);
    }
    SyncLyricsWindows();
}

void MainWindow::ResetPlaybackDisplay() {
    positionSeconds_ = 0.0;
    durationSeconds_ = 0.0;
    seeking_ = false;
    spectrum_.fill(0.0f);
    SendMessageW(seekSlider_, TBM_SETPOS, TRUE, 0);
    lastLyricIndex_ = -2;
    UpdateLyrics(0.0);
    InvalidateRect(hwnd_, &screenRect_, FALSE);
    InvalidateRect(hwnd_, &bottomRect_, FALSE);
}

void MainWindow::UpdateProgress() {
    UpdateSpectrum();
    if (trackTooltipActive_ || hoveredPlaylistItem_ >= 0) {
        POINT cursor{};
        GetCursorPos(&cursor);
        if (WindowFromPoint(cursor) != playlistBox_) {
            hoveredPlaylistItem_ = -1;
            UpdatePlaylistTooltip(-1);
        }
    }
    if (playlistWindow_ != nullptr && playlistBox_ != nullptr && IsWindowVisible(playlistWindow_)) {
        const int top = static_cast<int>(SendMessageW(playlistBox_, LB_GETTOPINDEX, 0, 0));
        if (top != playlistPaintedTop_) {
            InvalidateRect(playlistWindow_, nullptr, FALSE);
        }
    }
    if (!audio_ || !audio_->IsLoaded()) {
        return;
    }
    // 暂停或停止时不再按 50ms 刷新进度与时间，减少空闲重绘。
    if (!audio_->IsPlaying() && !seeking_) {
        return;
    }
    durationSeconds_ = audio_->Duration();
    if (!seeking_) {
        positionSeconds_ = std::clamp(audio_->CurrentTime(), 0.0, durationSeconds_ > 0.0 ? durationSeconds_ : 0.0);
        if (durationSeconds_ > 0.0) {
            const int value = static_cast<int>(std::lround(positionSeconds_ / durationSeconds_ * SeekRange));
            SendMessageW(seekSlider_, TBM_SETPOS, TRUE, std::clamp(value, 0, SeekRange));
        }
        UpdateLyrics(positionSeconds_);
        // 卡拉OK模式需要按时间连续刷新三种歌词的扫光进度。
        const double karaokeProgress = CurrentKaraokeProgress();
        if (settings_.lyricsKaraoke && lyricsWindow_ != nullptr && !lyrics_.empty()) {
            InvalidateRect(lyricsWindow_, nullptr, FALSE);
        }
        if (desktopLyrics_ != nullptr) {
            desktopLyrics_->SetKaraokeProgress(karaokeProgress);
        }
        if (fullscreenLyrics_ != nullptr) {
            fullscreenLyrics_->SetKaraokeProgress(karaokeProgress);
        }
    }
    EnableWindow(seekSlider_, durationSeconds_ > 0.0);
    InvalidateRect(hwnd_, &screenRect_, FALSE);
    InvalidateRect(hwnd_, &bottomRect_, FALSE);
}

// ===========================================================================
// 设置 / 媒体库 / 桌面歌词 / 全屏歌词 接线
// ===========================================================================

AppSettings& MainWindow::MutableSettings() {
    return settings_;
}

const AppSettings& MainWindow::Settings() const {
    return settings_;
}

bool MainWindow::IsSkinActive() const {
    return skin_.IsLoaded();
}

SkinManager::Palette MainWindow::SkinPalette() const {
    return skin_.CurrentPalette();
}

std::size_t MainWindow::MediaLibraryTrackCount() const {
    return mediaLibrary_.TrackCount();
}

void MainWindow::SetSettingsDialog(HWND dialog) {
    settingsDialog_ = dialog;
}

void MainWindow::SaveSettingsNow() {
    // 操作完成后立即落盘，避免退出或异常时丢失设置。
    if (hwnd_ != nullptr && !settingsSavedOnClose_) {
        SaveSettings();
    }
}

void MainWindow::UpdateSliderColors() {
    if (seekSlider_ == nullptr) {
        return;
    }
    if (skin_.IsLoaded()) {
        const SkinManager::Palette& palette = skin_.CurrentPalette();
        ui::SliderColors colors;
        colors.background = palette.screen;
        colors.channel = palette.accentDim;
        colors.active = palette.accent;
        colors.thumb = palette.accent;
        colors.useSpectrum = false; // 皮肤模式用主题色，不用经典彩虹频谱
        colors.transparent = true;  // 透出皮肤图片，不再出现屏幕黑底
        ui::SetSliderColors(seekSlider_, &colors);
        ui::SetSliderColors(volumeSlider_, &colors);
        for (HWND slider : equalizerSliders_) {
            ui::SetSliderColors(slider, &colors);
        }
    } else {
        ui::SetSliderColors(seekSlider_, nullptr);
        ui::SetSliderColors(volumeSlider_, nullptr);
        for (HWND slider : equalizerSliders_) {
            ui::SetSliderColors(slider, nullptr);
        }
    }
}

bool MainWindow::ApplySkin(const std::wstring& skinName) {
    const auto same = [](const std::wstring& left, const std::wstring& right) {
        return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
    };
    const std::vector<SkinManager::SkinInfo> available = SkinManager::AvailableSkins();
    // 经典界面按钮与其他皮肤统一为同款圆角图标：始终准备一套图标位图，
    // 取第一套可用皮肤即可（各皮肤图标形状、尺寸完全一致，仅配色不同）。
    if (!classicIcons_.HasIcon(L"play")) {
        for (const SkinManager::SkinInfo& info : available) {
            if (!info.directory.empty()) {
                classicIcons_.LoadIconsOnly(info.directory);
                break;
            }
        }
    }
    std::wstring resolvedId = SkinManager::ClassicSkinId();
    std::wstring directory;
    for (const SkinManager::SkinInfo& info : available) {
        if (same(info.id, skinName) || same(info.name, skinName)) {
            resolvedId = info.id;
            directory = info.directory;
            break;
        }
    }

    if (directory.empty()) {
        skin_.Load(std::wstring());
    } else if (!skin_.Load(directory)) {
        // Load 为事务式：失败时当前皮肤与设置保持不变，直接返回即可。
        return false;
    }
    settings_.skinName = resolvedId;

    if (hwnd_ != nullptr) {
        // 款式切换会改变窗口逻辑尺寸：保持左上角，按新款式重设窗口大小。
        int logicalWidth = 0;
        int logicalHeight = 0;
        SkinWindowSize(logicalWidth, logicalHeight);
        const int newWidth = ui::Scale(logicalWidth, dpi_);
        const int newHeight = ui::Scale(logicalHeight, dpi_);
        RECT current{};
        if (GetWindowRect(hwnd_, &current) &&
            (Width(current) != newWidth || Height(current) != newHeight)) {
            SetWindowPos(hwnd_, nullptr, current.left, current.top, newWidth, newHeight,
                SWP_NOZORDER | SWP_NOACTIVATE);
            if (!miniMode_) {
                normalWindowRect_ = RECT{ current.left, current.top,
                    current.left + newWidth, current.top + newHeight };
                hasNormalWindowRect_ = true;
            }
            MoveAttachedPanels();
        }
        UpdateSliderColors();
        // 经典与皮肤模式的列表框纵向位置不同（20+20 与 24+20），换肤后必须
        // 重新排版播放列表面板，否则列表框停在旧位置，表头横线与滑块错位。
        if (playlistWindow_ != nullptr) {
            LayoutPanel(playlistWindow_);
        }
        // 全屏歌词独立于主窗口绘制，换肤时必须重新传入主题色，否则会停留在旧配色。
        ApplyLyricAppearance();
        Layout();
        InvalidateRect(hwnd_, nullptr, TRUE);
        EnumChildWindows(hwnd_, [](HWND child, LPARAM) -> BOOL {
            InvalidateRect(child, nullptr, TRUE);
            UpdateWindow(child);
            return TRUE;
        }, 0);
        UpdateWindow(hwnd_);
        // 关键：这些面板是独立顶层窗口，其内部的 listbox / 滑块 / 编辑框都是子控件。
        // 仅重绘父面板不会触发子控件 WM_PAINT，导致换肤后子控件仍是旧配色、
        // 必须点一下才刷新。这里对面板本身及其所有子控件都强制立即重绘。
        for (HWND panel : { lyricsWindow_, playlistWindow_, equalizerWindow_ }) {
            if (panel != nullptr) {
                InvalidateRect(panel, nullptr, TRUE);
                EnumChildWindows(panel, [](HWND child, LPARAM) -> BOOL {
                    InvalidateRect(child, nullptr, TRUE);
                    UpdateWindow(child);
                    return TRUE;
                }, 0);
                UpdateWindow(panel);
            }
        }
    }
    return true;
}

void MainWindow::ApplyAllDefaults() {
    // 用户数据不属于默认样式，恢复设置时保留。
    const std::vector<std::wstring> playlist = settings_.playlist;
    const std::wstring currentTrack = settings_.currentTrackPath;
    const std::vector<SavedPlaylist> playlists = settings_.playlists;
    const int playlistIndex = currentPlaylistIndex_;
    const std::vector<std::wstring> mediaFolders = settings_.mediaLibraryFolders;

    // 退出迷你模式并清除当前布局状态，随后应用安装包提供的默认布局。
    ShowPanel(PanelKind::Lyrics, false);
    ShowPanel(PanelKind::Playlist, false);
    ShowPanel(PanelKind::Equalizer, false);
    settings_.lyricsWindow.reset();
    settings_.playlistWindow.reset();
    settings_.equalizerWindow.reset();
    settings_.miniLyricsWindow.reset();
    if (miniMode_) {
        ToggleMiniMode(false);
    }

    settings_ = settingsStore_.LoadDefaults();
    settings_.playlist = playlist;
    settings_.currentTrackPath = currentTrack;
    settings_.playlists = playlists;
    if (settings_.playlists.empty()) {
        settings_.playlists.push_back(SavedPlaylist{ L"默认列表", playlist, currentTrack });
    }
    settings_.currentPlaylistIndex = std::clamp(playlistIndex, 0,
        static_cast<int>(settings_.playlists.size()) - 1);
    settings_.mediaLibraryFolders = mediaFolders;
    currentPlaylistIndex_ = settings_.currentPlaylistIndex;
    mediaLibrary_.SetFolders(settings_.mediaLibraryFolders, settings_.mediaLibraryAutoUpdate,
        [this] { PostMessageW(hwnd_, WmAppMediaLibraryChanged, 0, 0); });

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    int logicalWidth = 0;
    int logicalHeight = 0;
    SkinWindowSize(logicalWidth, logicalHeight);
    const int width = ui::Scale(logicalWidth, dpi_);
    const int height = ui::Scale(logicalHeight, dpi_);
    const int defaultX = settings_.windowX.value_or(workArea.left + (Width(workArea) - width) / 2);
    const int defaultY = settings_.windowY.value_or(workArea.top + (Height(workArea) - height) / 2);
    const int x = std::clamp<int>(defaultX, workArea.left, std::max(workArea.left, workArea.right - width));
    const int y = std::clamp<int>(defaultY, workArea.top, std::max(workArea.top, workArea.bottom - height));
    SetWindowPos(hwnd_, HWND_NOTOPMOST, x, y, width, height, SWP_NOACTIVATE);
    GetWindowRect(hwnd_, &normalWindowRect_);
    hasNormalWindowRect_ = true;

    for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
        const std::size_t index = static_cast<std::size_t>(kind);
        const SavedWindowBounds* saved = nullptr;
        if (kind == PanelKind::Lyrics && settings_.lyricsWindow) {
            saved = &*settings_.lyricsWindow;
        } else if (kind == PanelKind::Playlist && settings_.playlistWindow) {
            saved = &*settings_.playlistWindow;
        } else if (kind == PanelKind::Equalizer && settings_.equalizerWindow) {
            saved = &*settings_.equalizerWindow;
        }
        if (saved == nullptr) {
            continue;
        }
        panelAttached_[index] = saved->attached;
        panelOffsets_[index] = POINT{ saved->offsetX, saved->offsetY };
        const int panelWidth = kind == PanelKind::Equalizer ? ui::Scale(270, dpi_) : saved->width;
        const int panelHeight = kind == PanelKind::Equalizer ? ui::Scale(168, dpi_) : saved->height;
        SetWindowPos(PanelHandle(kind), nullptr, saved->x, saved->y, panelWidth, panelHeight,
            SWP_NOZORDER | SWP_NOACTIVATE);
        ShowPanel(kind, saved->visible);
    }

    if (audio_) {
        audio_->SetVolume(settings_.volume);
        audio_->SetMuted(settings_.isMuted);
        audio_->SetEqualizerEnabled(settings_.equalizerEnabled);
        for (int band = 0; band < MediaEnginePlayer::EqualizerBandCount; ++band) {
            audio_->SetEqualizerGain(band, settings_.equalizerGains[static_cast<std::size_t>(band)]);
        }
    }
    ApplyTopmost();
    ApplySkin(settings_.skinName);
    RecreateFonts();
    ApplyLyricAppearance();
    ApplyDesktopLyrics();
    ApplyFullscreen();
    ApplyLyricsAutoFit();
    UpdateEqualizerControls();
    UpdateTransportState();
    if (volumeSlider_ != nullptr) {
        SendMessageW(volumeSlider_, TBM_SETPOS, TRUE, settings_.volume);
    }
    if (modeCombo_ != nullptr) {
        SendMessageW(modeCombo_, CB_SETCURSEL, static_cast<int>(settings_.playbackMode), 0);
    }
    RefreshPlaylist(true);
    LoadLyrics(playlist_.CurrentTrack());
    Layout();
    InvalidateRect(hwnd_, nullptr, TRUE);
    if (lyricsWindow_ != nullptr) {
        InvalidateRect(lyricsWindow_, nullptr, TRUE);
    }
    if (playlistWindow_ != nullptr) {
        InvalidateRect(playlistWindow_, nullptr, TRUE);
    }
    if (equalizerWindow_ != nullptr) {
        InvalidateRect(equalizerWindow_, nullptr, TRUE);
    }
    SaveSettingsNow();
}

void MainWindow::ShowSettingsDialog() {
    if (settingsDialog_ != nullptr && IsWindow(settingsDialog_)) {
        SetForegroundWindow(settingsDialog_);
        return;
    }
    lockking::ShowSettingsDialog(instance_, hwnd_, this);
}

void MainWindow::ApplyMediaLibrary() {
    PostMessageW(hwnd_, WmAppApplyMediaLibrary, 0, 0);
    RefreshSettingsDialogMediaCount(settingsDialog_);
}

void MainWindow::AddMediaLibraryToPlaylist() {
    // 媒体库只针对“默认列表”（索引 0）。若当前不在默认列表，则写入其已保存内容，
    // 避免切换列表打断正在播放的内容。
    const std::vector<AudioTrack> tracks = mediaLibrary_.SnapshotTracks();
    if (tracks.empty() || settings_.playlists.empty()) {
        return;
    }
    constexpr int kDefaultPlaylist = 0;
    if (currentPlaylistIndex_ == kDefaultPlaylist) {
        std::vector<std::wstring> paths;
        paths.reserve(tracks.size());
        for (const AudioTrack& track : tracks) {
            if (playlist_.FindByPath(track.filePath) == nullptr) {
                paths.push_back(track.filePath);
            }
        }
        if (paths.empty()) {
            return;
        }
        playlist_.AddFiles(paths);
        UpdateTrackDurations();
        RefreshPlaylist();
    } else {
        SavedPlaylist& saved = settings_.playlists[0];
        int added = 0;
        for (const AudioTrack& track : tracks) {
            bool exists = false;
            for (const std::wstring& path : saved.tracks) {
                if (_wcsicmp(path.c_str(), track.filePath.c_str()) == 0) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                saved.tracks.push_back(track.filePath);
                ++added;
            }
        }
        if (added > 0) {
            settingsStore_.Save(settings_);
        }
    }
    statusText_ = L"媒体库已加入默认列表";
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::SyncMediaLibraryToPlaylist() {
    if (!settings_.mediaLibraryAutoUpdate || settings_.mediaLibraryFolders.empty() ||
        settings_.playlists.empty()) {
        return;
    }
    const std::vector<AudioTrack> tracks = mediaLibrary_.SnapshotTracks();
    if (tracks.empty()) {
        // 目录暂时不可用时不执行删除，避免误删播放列表内容。
        return;
    }
    const auto folderMatches = [this](const std::wstring& path, std::wstring* matchedFolder) {
        for (const std::wstring& raw : settings_.mediaLibraryFolders) {
            std::wstring folder = raw;
            while (!folder.empty() && (folder.back() == L'\\' || folder.back() == L'/')) {
                folder.pop_back();
            }
            if (folder.empty() || path.size() < folder.size()) {
                continue;
            }
            if (_wcsnicmp(path.c_str(), folder.c_str(), folder.size()) != 0) {
                continue;
            }
            if (path.size() == folder.size() || path[folder.size()] == L'\\' ||
                path[folder.size()] == L'/') {
                if (matchedFolder != nullptr) {
                    *matchedFolder = folder;
                }
                return true;
            }
        }
        return false;
    };

    constexpr int kDefaultPlaylist = 0;
    if (currentPlaylistIndex_ == kDefaultPlaylist) {
        std::vector<std::wstring> addPaths;
        for (const AudioTrack& track : tracks) {
            if (playlist_.FindByPath(track.filePath) == nullptr) {
                addPaths.push_back(track.filePath);
            }
        }
        std::vector<std::uint64_t> removeIds;
        for (const AudioTrack& track : playlist_.Tracks()) {
            std::wstring folder;
            if (!folderMatches(track.filePath, &folder)) {
                continue;
            }
            if (GetFileAttributesW(folder.c_str()) == INVALID_FILE_ATTRIBUTES) {
                continue;
            }
            if (GetFileAttributesW(track.filePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
                removeIds.push_back(track.id);
            }
        }
        if (addPaths.empty() && removeIds.empty()) {
            return;
        }
        if (!addPaths.empty()) {
            playlist_.AddFiles(addPaths);
            UpdateTrackDurations();
        }
        if (!removeIds.empty()) {
            playlist_.RemoveIds(removeIds);
        }
        RefreshPlaylist();
    } else {
        SavedPlaylist& saved = settings_.playlists[kDefaultPlaylist];
        bool changed = false;
        for (const AudioTrack& track : tracks) {
            bool exists = false;
            for (const std::wstring& path : saved.tracks) {
                if (_wcsicmp(path.c_str(), track.filePath.c_str()) == 0) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                saved.tracks.push_back(track.filePath);
                changed = true;
            }
        }
        const std::size_t before = saved.tracks.size();
        saved.tracks.erase(std::remove_if(saved.tracks.begin(), saved.tracks.end(),
            [&](const std::wstring& path) {
                std::wstring folder;
                if (!folderMatches(path, &folder)) {
                    return false;
                }
                if (GetFileAttributesW(folder.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    return false;
                }
                return GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
            }), saved.tracks.end());
        if (saved.tracks.size() != before) {
            changed = true;
        }
        if (changed) {
            settingsStore_.Save(settings_);
        }
    }
}

double MainWindow::CurrentKaraokeProgress() const {
    if (!settings_.lyricsKaraoke || lyrics_.empty()) {
        return -1.0;
    }
    const std::size_t index = static_cast<std::size_t>(std::clamp(lastLyricIndex_, 0,
        static_cast<int>(lyrics_.size()) - 1));
    const double start = lyrics_[index].timeSeconds;
    double end = index + 1 < lyrics_.size() ? lyrics_[index + 1].timeSeconds : start + 5.0;
    if (end - start < 0.1) {
        end = start + 5.0;
    }
    return std::clamp((positionSeconds_ - start) / (end - start), 0.0, 1.0);
}

void MainWindow::SyncLyricsWindows() {    if (desktopLyrics_ != nullptr) {
        if (lyrics_.empty()) {
            desktopLyrics_->SetLines(std::vector<std::wstring>{ currentLyric_ }, 0);
        } else {
            std::vector<std::wstring> lines;
            lines.reserve(lyrics_.size());
            for (const LrcLine& line : lyrics_) {
                lines.push_back(line.text);
            }
            const int index = std::clamp(lastLyricIndex_, 0, static_cast<int>(lines.size()) - 1);
            desktopLyrics_->SetLines(lines, index);
        }
    }
    SyncFullscreenLyrics();
}

// 全屏歌词与歌词面板一致：传入完整歌词，由全屏窗口按高度绘制多行。
void MainWindow::SyncFullscreenLyrics() {
    if (fullscreenLyrics_ == nullptr) {
        return;
    }
    if (lyrics_.empty()) {
        fullscreenLyrics_->SetLines(std::vector<std::wstring>{ currentLyric_ }, 0);
        return;
    }
    std::vector<std::wstring> lines;
    lines.reserve(lyrics_.size());
    for (const LrcLine& line : lyrics_) {
        lines.push_back(line.text);
    }
    fullscreenLyrics_->SetLines(lines, std::max(0, lastLyricIndex_));
}

void MainWindow::ApplyLyricAppearance() {
    if (desktopLyrics_ != nullptr) {
        const DesktopLyricsSettings& s = settings_.desktopLyrics;
        desktopLyrics_->SetFontFace(settings_.lyricsFontFace.c_str());
        // 单行显示 / 左对齐只作用于桌面歌词。
        desktopLyrics_->SetDisplayMode(!settings_.lyricsSingleLine);
        desktopLyrics_->SetPaddingX(settings_.lyricsPaddingX);
        desktopLyrics_->SetFontSize(s.fontSize);
        desktopLyrics_->SetColor(s.color);
        desktopLyrics_->SetGradientColors(s.color2, s.color3);
    }
    if (fullscreenLyrics_ != nullptr) {
        fullscreenLyrics_->SetFontFace(settings_.lyricsFontFace.c_str());
        fullscreenLyrics_->SetFontSize(settings_.fullscreenLyricsFontSize);
        if (skin_.IsLoaded()) {
            // 全屏歌词是独立顶层窗口，必须显式使用皮肤调色板，不能停留在经典蓝。
            const SkinManager::Palette& palette = skin_.CurrentPalette();
            fullscreenLyrics_->SetColors(palette.accent, palette.muted, palette.background);
            fullscreenLyrics_->SetGradientColors(
                BlendColors(palette.accent, palette.text, 0.45), palette.text);
        } else {
            fullscreenLyrics_->SetColors(settings_.fullscreenLyricsColor,
                RGB(115, 157, 181), ChromeColor);
            fullscreenLyrics_->SetGradientColors(settings_.fullscreenLyricsColor2,
                settings_.fullscreenLyricsColor3);
        }
    }
    // 桌面歌词切换单线 / 两行后需要立即重新同步歌词行。
    SyncLyricsWindows();
    // 卡拉OK开关变化时同步三种歌词的扫光状态。
    const double karaokeProgress = CurrentKaraokeProgress();
    if (desktopLyrics_ != nullptr) {
        desktopLyrics_->SetKaraokeProgress(karaokeProgress);
    }
    if (fullscreenLyrics_ != nullptr) {
        fullscreenLyrics_->SetKaraokeProgress(karaokeProgress);
    }
}

void MainWindow::ApplyDesktopLyrics() {
    // 桌面歌词与全屏歌词互斥：显示桌面歌词时关闭全屏歌词。
    if (settings_.desktopLyrics.visible && settings_.lyricsFullscreen) {
        settings_.lyricsFullscreen = false;
        ApplyFullscreen();
    }
    if (desktopLyrics_ == nullptr) {
        return;
    }
    const DesktopLyricsSettings& s = settings_.desktopLyrics;
    desktopLyrics_->SetLocked(s.locked);
    desktopLyrics_->SetAutoFit(settings_.lyricsAutoFit);
    ApplyLyricAppearance();
    if (s.visible) {
        desktopLyrics_->Show();
    } else {
        desktopLyrics_->Hide();
    }
    SyncLyricsWindows();
    if (lyricsWindow_ != nullptr) {
        InvalidateRect(lyricsWindow_, nullptr, FALSE);
    }
}

void MainWindow::ApplyLyricsFonts() {
    // 面板歌词字号走 lyricFont_，桌面 / 全屏歌词各自独立。
    RecreateFonts();
    ApplyLyricAppearance();
    if (fullscreenLyrics_ != nullptr) {
        SyncFullscreenLyrics();
    }
    if (lyricsWindow_ != nullptr) {
        InvalidateRect(lyricsWindow_, nullptr, FALSE);
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ApplyLyricsColors() {
    ApplyLyricAppearance();
    if (lyricsWindow_ != nullptr) {
        InvalidateRect(lyricsWindow_, nullptr, FALSE);
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ApplyFullscreen() {
    // 全屏歌词与桌面歌词互斥：显示全屏歌词时关闭桌面歌词。
    if (settings_.lyricsFullscreen && settings_.desktopLyrics.visible) {
        settings_.desktopLyrics.visible = false;
        ApplyDesktopLyrics();
    }
    if (fullscreenLyrics_ == nullptr) {
        return;
    }
    // 全屏歌词字号独立设置，配色与播放器窗口一致。
    ApplyLyricAppearance();
    if (settings_.lyricsFullscreen) {
        fullscreenLyrics_->Show(hwnd_);
    } else {
        fullscreenLyrics_->Hide();
    }
    SyncFullscreenLyrics();
    if (lyricsWindow_ != nullptr) {
        InvalidateRect(lyricsWindow_, nullptr, FALSE);
    }
}

void MainWindow::ApplyLyricsAutoFit() {
    if (desktopLyrics_ != nullptr) {
        desktopLyrics_->SetAutoFit(settings_.lyricsAutoFit);
    }
    AutoFitLyricsPanel();
}

void MainWindow::ToggleDesktopLyrics() {
    settings_.desktopLyrics.visible = !settings_.desktopLyrics.visible;
    ApplyDesktopLyrics();
    SaveSettingsNow();
    if (settingsDialog_ != nullptr && IsWindow(settingsDialog_)) {
        CheckDlgButton(settingsDialog_, IDC_LRC_DESKTOP,
            settings_.desktopLyrics.visible ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(settingsDialog_, IDC_LRC_FULLSCREEN,
            settings_.lyricsFullscreen ? BST_CHECKED : BST_UNCHECKED);
    }
    if (lyricsWindow_ != nullptr) {
        InvalidateRect(lyricsWindow_, nullptr, FALSE);
    }
}

void MainWindow::ToggleFullscreenLyrics() {
    settings_.lyricsFullscreen = !settings_.lyricsFullscreen;
    ApplyFullscreen();
    SaveSettingsNow();
    if (settingsDialog_ != nullptr && IsWindow(settingsDialog_)) {
        CheckDlgButton(settingsDialog_, IDC_LRC_FULLSCREEN,
            settings_.lyricsFullscreen ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(settingsDialog_, IDC_LRC_DESKTOP,
            settings_.desktopLyrics.visible ? BST_CHECKED : BST_UNCHECKED);
    }
    if (lyricsWindow_ != nullptr) {
        InvalidateRect(lyricsWindow_, nullptr, FALSE);
    }
}

void MainWindow::OpenConvertDialog() {
    ShowConvertDialog();
}

void MainWindow::OpenFileAssociation() {
    AssociateMediaFiles();
}

void MainWindow::AutoFitLyricsPanel() {
    // 禁用自适应或歌词窗口不可见时跳过；加载歌词时若宽度不足，
    // 自动扩展到最长一句所需的宽度（不会自动缩小，避免打断用户调整）。
    if (!settings_.lyricsAutoFit || lyricsWindow_ == nullptr ||
        !IsWindowVisible(lyricsWindow_) || lyrics_.empty()) {
        return;
    }

    int widest = 0;
    HDC dc = GetDC(hwnd_);
    if (dc != nullptr) {
        const HGDIOBJ oldFont = SelectObject(dc, lyricFont_);
        for (const LrcLine& line : lyrics_) {
            if (line.text.empty()) {
                continue;
            }
            SIZE size{};
            if (GetTextExtentPoint32W(dc, line.text.c_str(),
                    static_cast<int>(line.text.size()), &size)) {
                widest = std::max(widest, static_cast<int>(size.cx));
            }
        }
        SelectObject(dc, oldFont);
        ReleaseDC(hwnd_, dc);
    }
    if (widest <= 0) {
        return;
    }

    RECT rect{};
    if (!GetWindowRect(lyricsWindow_, &rect)) {
        return;
    }
    const int currentHeight = Height(rect);
    const int padding = ui::Scale(18, dpi_) * 2 + ui::Scale(8, dpi_);
    int desiredWidth = widest + padding;

    const RECT workArea = WorkAreaForMonitor(
        MonitorFromWindow(lyricsWindow_, MONITOR_DEFAULTTONEAREST));
    const int workWidth = Width(workArea);
    const SkinLayoutSpec lyricsSpec = CurrentSkinLayout();
    const int minWidth = ui::Scale(miniMode_ ? lyricsSpec.miniWidth : lyricsSpec.width, dpi_);
    const int maxWidth = std::max(minWidth, workWidth * 8 / 10);
    desiredWidth = std::clamp(desiredWidth, minWidth, maxWidth);

    const int currentWidth = Width(rect);
    if (desiredWidth <= currentWidth) {
        return;
    }

    int x = rect.left;
    const std::size_t index = static_cast<std::size_t>(PanelKind::Lyrics);
    if (panelAttached_[index]) {
        // 附着在主窗口时保持左边界与附件关系，只向右扩展，受工作区限制。
        const int available = workArea.right - x - ui::Scale(8, dpi_);
        desiredWidth = std::max(minWidth, std::min(desiredWidth, available));
    } else if (x + desiredWidth > workArea.right) {
        x = std::max(workArea.left, workArea.right - desiredWidth);
    }

    if (desiredWidth > currentWidth || x != rect.left) {
        SetWindowPos(lyricsWindow_, nullptr, x, rect.top, desiredWidth, currentHeight,
            SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(lyricsWindow_, nullptr, FALSE);
    }
}

void MainWindow::RememberMiniLyricsLayout() {
    if (!miniMode_ || lyricsWindow_ == nullptr) {
        return;
    }
    RECT rect{};
    if (!GetWindowRect(lyricsWindow_, &rect)) {
        return;
    }
    UpdatePanelAttachment(PanelKind::Lyrics, rect);
    const std::size_t index = static_cast<std::size_t>(PanelKind::Lyrics);
    SavedWindowBounds bounds;
    bounds.x = rect.left;
    bounds.y = rect.top;
    bounds.width = Width(rect);
    bounds.height = Height(rect);
    bounds.visible = minimizedToTray_ ? panelsBeforeTray_[index] : IsWindowVisible(lyricsWindow_) != FALSE;
    bounds.attached = panelAttached_[index];
    bounds.offsetX = panelOffsets_[index].x;
    bounds.offsetY = panelOffsets_[index].y;
    settings_.miniLyricsWidth = bounds.width;
    settings_.miniLyricsWindow = bounds;
}

void MainWindow::SaveSettings() {
    SaveCurrentPlaylist();

    if (miniMode_) {
        RECT miniBounds{};
        if (GetWindowRect(hwnd_, &miniBounds)) {
            settings_.miniWindowX = miniBounds.left;
            settings_.miniWindowY = miniBounds.top;
        }
        if (hasNormalWindowRect_) {
            settings_.windowX = normalWindowRect_.left;
            settings_.windowY = normalWindowRect_.top;
            settings_.windowWidth = Width(normalWindowRect_);
            settings_.windowHeight = Height(normalWindowRect_);
        }
    } else {
        WINDOWPLACEMENT placement{ sizeof(placement) };
        if (GetWindowPlacement(hwnd_, &placement)) {
            const RECT& bounds = placement.rcNormalPosition;
            settings_.windowX = bounds.left;
            settings_.windowY = bounds.top;
            settings_.windowWidth = bounds.right - bounds.left;
            settings_.windowHeight = bounds.bottom - bounds.top;
        }
    }
    settings_.miniMode = miniMode_;
    for (PanelKind kind : { PanelKind::Lyrics, PanelKind::Playlist, PanelKind::Equalizer }) {
        HWND panel = PanelHandle(kind);
        if (panel == nullptr) {
            continue;
        }
        RECT rect{};
        if (!GetWindowRect(panel, &rect)) {
            continue;
        }
        const std::size_t index = static_cast<std::size_t>(kind);
        if (miniMode_ && kind == PanelKind::Lyrics) {
            RememberMiniLyricsLayout();
            SavedWindowBounds normalLyrics = hasLyricsBeforeMini_ ? lyricsBeforeMini_ :
                settings_.lyricsWindow.value_or(SavedWindowBounds{});
            if (!hasLyricsBeforeMini_ && !settings_.lyricsWindow) {
                normalLyrics.x = rect.left;
                normalLyrics.y = rect.top;
            }
            const bool panelVisible = minimizedToTray_ ? panelsBeforeTray_[index] : IsWindowVisible(panel) != FALSE;
            normalLyrics.visible = panelsBeforeMini_[index] || panelVisible;
            settings_.lyricsWindow = normalLyrics;
            continue;
        }
        SavedWindowBounds bounds;
        bounds.x = rect.left;
        bounds.y = rect.top;
        bounds.width = Width(rect);
        bounds.height = Height(rect);
        bounds.visible = minimizedToTray_ ? panelsBeforeTray_[index] :
            miniMode_ ? panelsBeforeMini_[index] : IsWindowVisible(panel) != FALSE;
        bounds.attached = panelAttached_[index];
        bounds.offsetX = panelOffsets_[index].x;
        bounds.offsetY = panelOffsets_[index].y;
        if (kind == PanelKind::Lyrics) {
            settings_.lyricsWindow = bounds;
        } else if (kind == PanelKind::Playlist) {
            settings_.playlistWindow = bounds;
        } else {
            settings_.equalizerWindow = bounds;
        }
    }
    if (audio_) {
        settings_.equalizerEnabled = audio_->IsEqualizerEnabled();
        for (int band = 0; band < MediaEnginePlayer::EqualizerBandCount; ++band) {
            settings_.equalizerGains[static_cast<std::size_t>(band)] = audio_->GetEqualizerGain(band);
        }
    }
    if (desktopLyrics_ != nullptr) {
        desktopLyrics_->SaveSettings(settings_.desktopLyrics);
    }
    settings_.lyricsFullscreen = fullscreenLyrics_ != nullptr && fullscreenLyrics_->IsVisible();
    settingsStore_.Save(settings_);
}

void MainWindow::PlayTrack(const AudioTrack& track, bool resetQueue) {
    if (!IsExistingFile(track.filePath)) {
        statusText_ = L"文件不存在，请移除后重新添加";
        ShowError(L"找不到音频文件：\n" + track.filePath);
        UpdateTransportState();
        return;
    }

    if (resetQueue) {
        playlist_.SetCurrentById(track.id);
        playbackQueue_ = playlist_;
    } else {
        playbackQueue_.SetCurrentById(track.id);
        if (const AudioTrack* active = playlist_.FindByPath(track.filePath)) {
            playlist_.SetCurrentById(active->id);
        } else {
            playlist_.SetCurrentById(0);
        }
    }
    RefreshPlaylist(true);
    ResetPlaybackDisplay();
    LoadLyrics(&track);
    std::wstring error;
    if (!audio_->Play(track.filePath, error)) {
        ResetPlaybackDisplay();
        statusText_ = L"播放失败，请检查文件格式或音频设备";
        UpdateTransportState();
        ShowError(L"无法播放“" + track.DisplayName() + L"”。\n\n" + error);
        return;
    }
    BeginFadeIn();
    statusText_ = L"正在播放：" + track.DisplayName();
    UpdateTransportState();
}

void MainWindow::TogglePlayback() {
    if (!audio_) {
        return;
    }
    if (audio_->IsPlaying()) {
        if (BeginFadeOut(PendingFadeAction::Pause)) {
            return;
        }
        audio_->Pause();
        statusText_ = L"播放已暂停";
        UpdateTransportState();
        return;
    }
    if (audio_->IsPaused()) {
        audio_->Resume();
        BeginFadeIn();
        const AudioTrack* playing = playbackQueue_.CurrentTrack();
        if (playing == nullptr) {
            playing = playlist_.CurrentTrack();
        }
        statusText_ = L"正在播放：" + (playing != nullptr ? playing->DisplayName() : L"");
        UpdateTransportState();
        return;
    }
    if (const AudioTrack* track = playlist_.CurrentTrack()) {
        PlayTrack(*track);
    } else if (!playlist_.Tracks().empty()) {
        PlayTrack(playlist_.Tracks().front());
    }
}

void MainWindow::PlayNext() {
    if (audio_ && audio_->IsLoaded() && !playbackQueue_.Tracks().empty()) {
        if (const AudioTrack* track = playbackQueue_.Next(settings_.playbackMode, false)) {
            PlayTrack(*track, false);
        }
    } else if (const AudioTrack* track = playlist_.Next(settings_.playbackMode, false)) {
        PlayTrack(*track);
    }
}

void MainWindow::PlayPrevious() {
    if (audio_ && audio_->IsLoaded() && !playbackQueue_.Tracks().empty()) {
        if (const AudioTrack* track = playbackQueue_.Previous()) {
            PlayTrack(*track, false);
        }
    } else if (const AudioTrack* track = playlist_.Previous()) {
        PlayTrack(*track);
    }
}

void MainWindow::StopPlayback(const std::wstring& status) {
    if (audio_ && audio_->IsPlaying() && BeginFadeOut(PendingFadeAction::Stop)) {
        pendingFadeStatus_ = status;
        return;
    }
    if (audio_) {
        audio_->Stop();
    }
    playbackQueue_.Clear();
    ResetPlaybackDisplay();
    statusText_ = status;
    UpdateTransportState();
}

void MainWindow::HandleMediaEvents() {
    if (!audio_ || closing_) {
        return;
    }
    const auto events = audio_->DrainEvents();
    for (const MediaEvent& event : events) {
        if (closing_ || event.session != audio_->SessionId()) {
            continue;
        }
        if (event.type == MediaEventType::StateChanged) {
            UpdateTransportState();
        } else if (event.type == MediaEventType::Ended) {
            HandlePlaybackEnded();
            break;
        } else if (event.type == MediaEventType::Error) {
            HandlePlaybackError(event.error);
            break;
        }
    }
}

void MainWindow::HandlePlaybackEnded() {
    const bool usePlaybackQueue = !playbackQueue_.Tracks().empty();
    const Playlist& queue = usePlaybackQueue ? playbackQueue_ : playlist_;
    if (const AudioTrack* track = queue.Next(settings_.playbackMode, true)) {
        PlayTrack(*track, !usePlaybackQueue);
        return;
    }
    StopPlayback(L"列表播放完毕");
}

void MainWindow::HandlePlaybackError(const std::wstring& error) {
    if (closing_) {
        return;
    }
    audio_->Stop();
    playbackQueue_.Clear();
    ResetPlaybackDisplay();
    statusText_ = L"音频播放中断";
    UpdateTransportState();
    ShowError(L"音频播放中断：\n" + error);
}

void MainWindow::OpenFiles(const std::vector<std::wstring>& paths) {
    if (paths.empty()) {
        return;
    }
    AddAudioFiles(paths);
    for (const std::wstring& path : paths) {
        const AudioTrack* track = playlist_.FindByPath(path);
        if (track != nullptr) {
            playlist_.SetCurrentById(track->id);
            LoadLyrics(track);
            RefreshPlaylist(true);
            PlayTrack(*track);
            break;
        }
    }
}

void MainWindow::AssociateMediaFiles() {
    // 若从设置窗口触发，以设置窗口为所有者，保持模态关系正确。
    HWND owner = (settingsDialog_ != nullptr && IsWindow(settingsDialog_)) ? settingsDialog_ : hwnd_;
    const int answer = MessageBoxW(owner,
        L"将把常见音视频文件关联到开锁哥，使用新 logo 作为文件图标，并将开锁哥设为打开程序。是否继续？",
        AppTitle, MB_YESNO | MB_ICONQUESTION);
    if (answer != IDYES) {
        return;
    }

    wchar_t modulePath[MAX_PATH]{};
    const DWORD pathLength = GetModuleFileNameW(AppInstance(), modulePath, MAX_PATH);
    if (pathLength == 0 || pathLength >= MAX_PATH) {
        ShowError(L"无法获取播放器路径，未修改文件关联。");
        return;
    }
    const std::wstring exePath(modulePath, pathLength);
    const std::wstring openCommand = L"\"" + exePath + L"\" \"%1\"";
    const auto writeDefault = [](const std::wstring& keyPath, const std::wstring& value) {
        HKEY key = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, keyPath.c_str(), 0, nullptr, 0,
            KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
            return false;
        }
        const LSTATUS result = RegSetValueExW(key, nullptr, 0, REG_SZ,
            reinterpret_cast<const BYTE*>(value.c_str()),
            static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(key);
        return result == ERROR_SUCCESS;
    };

    bool success = true;
    const auto registerType = [&](const wchar_t* progId, const wchar_t* description,
        std::initializer_list<const wchar_t*> extensions) {
        const std::wstring root = L"Software\\Classes\\" + std::wstring(progId);
        const std::wstring icon = L"\"" + exePath + L"\",0";
        success = writeDefault(root, description) && success;
        success = writeDefault(root + L"\\DefaultIcon", icon) && success;
        success = writeDefault(root + L"\\shell\\open\\command", openCommand) && success;
        for (const wchar_t* extension : extensions) {
            success = writeDefault(L"Software\\Classes\\" + std::wstring(extension), progId) && success;
        }
    };

    registerType(L"KaiSuoGePlayer.Audio", L"开锁哥音频文件", {
        L".mp3", L".mp2", L".wav", L".wave", L".flac", L".wma", L".m4a", L".m4b",
        L".aac", L".aif", L".aiff", L".ogg", L".oga", L".opus", L".ape", L".wv",
        L".tta", L".alac", L".ac3", L".dts", L".amr", L".au", L".ra", L".mid", L".midi"
    });
    registerType(L"KaiSuoGePlayer.Video", L"开锁哥视频文件", {
        L".mp4", L".3gp", L".3g2", L".avi", L".mkv", L".mov", L".wmv", L".mpg",
        L".mpeg", L".m4v", L".ts", L".m2ts", L".vob", L".webm", L".flv", L".rmvb", L".asf"
    });

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    MessageBoxW(owner, success ?
        L"音视频关联已写入并刷新图标。若 Windows 已保留其他默认应用，请在系统“默认应用”设置中选择开锁哥。" :
        L"部分文件关联未能写入，请检查当前用户权限后重试。",
        AppTitle, MB_OK | (success ? MB_ICONINFORMATION : MB_ICONWARNING));
}

void MainWindow::ImportPlaylistDialog() {
    IFileOpenDialog* dialog = nullptr;
    HRESULT result = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&dialog));
    if (FAILED(result)) {
        ShowError(ui::HResultMessage(result));
        return;
    }
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR);
    dialog->SetTitle(L"导入播放列表");
    const COMDLG_FILTERSPEC filters[] = {
        { L"播放列表文件", L"*.m3u;*.m3u8;*.pls" },
        { L"所有文件", L"*.*" }
    };
    dialog->SetFileTypes(2, filters);
    dialog->SetFileTypeIndex(1);
    result = dialog->Show(hwnd_);
    if (SUCCEEDED(result)) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && item != nullptr) {
            wchar_t* path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path != nullptr) {
                const int added = playlist_.ImportPlaylist(path);
                if (added < 0) {
                    ShowError(L"无法读取该播放列表文件。");
                } else {
                    UpdateTrackDurations();
                    if (playlist_.CurrentTrack() == nullptr && !playlist_.Tracks().empty()) {
                        playlist_.SelectFirst();
                        LoadLyrics(playlist_.CurrentTrack());
                    }
                    RefreshPlaylist(playlist_.CurrentTrack() != nullptr);
                    InvalidateRect(hwnd_, &bottomRect_, FALSE);
                    SaveSettingsNow();
                    if (added == 0) {
                        MessageBoxW(hwnd_, L"播放列表内没有可添加的新歌曲。", L"导入播放列表",
                            MB_OK | MB_ICONINFORMATION);
                    }
                }
                CoTaskMemFree(path);
            }
            item->Release();
        }
    } else if (result != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        ShowError(ui::HResultMessage(result));
    }
    dialog->Release();
}

void MainWindow::ExportPlaylistDialog() {
    IFileSaveDialog* dialog = nullptr;
    HRESULT result = CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&dialog));
    if (FAILED(result)) {
        ShowError(ui::HResultMessage(result));
        return;
    }
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST |
        FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR);
    dialog->SetTitle(L"导出播放列表");
    const COMDLG_FILTERSPEC filters[] = {
        { L"M3U8 播放列表", L"*.m3u8" },
        { L"M3U 播放列表", L"*.m3u" },
        { L"PLS 播放列表", L"*.pls" }
    };
    dialog->SetFileTypes(3, filters);
    dialog->SetFileTypeIndex(1);
    dialog->SetDefaultExtension(L"m3u8");
    dialog->SetFileName(L"播放列表.m3u8");
    result = dialog->Show(hwnd_);
    if (SUCCEEDED(result)) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && item != nullptr) {
            wchar_t* path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path != nullptr) {
                const int exported = playlist_.ExportPlaylist(path);
                if (exported < 0) {
                    ShowError(L"无法写入所选位置，播放列表未导出。");
                } else {
                    std::wstring message = L"已导出 " + std::to_wstring(exported) + L" 首歌曲。";
                    MessageBoxW(hwnd_, message.c_str(), L"导出播放列表", MB_OK | MB_ICONINFORMATION);
                }
                CoTaskMemFree(path);
            }
            item->Release();
        }
    } else if (result != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        ShowError(ui::HResultMessage(result));
    }
    dialog->Release();
}

void MainWindow::FocusCurrentTrack() {
    const AudioTrack* current = playlist_.CurrentTrack();
    if (current == nullptr || playlistBox_ == nullptr) {
        return;
    }
    const int count = static_cast<int>(SendMessageW(playlistBox_, LB_GETCOUNT, 0, 0));
    for (int index = 0; index < count; ++index) {
        if (static_cast<std::uint64_t>(SendMessageW(playlistBox_, LB_GETITEMDATA, index, 0)) != current->id) {
            continue;
        }
        SendMessageW(playlistBox_, LB_SETSEL, FALSE, static_cast<LPARAM>(-1));
        SendMessageW(playlistBox_, LB_SETSEL, TRUE, index);
        SendMessageW(playlistBox_, LB_SETCARETINDEX, index, FALSE);
        // 当前曲目置顶为第一首，高亮指示条显示在列表顶部。
        SetPlaylistTopIndex(index);
        InvalidateRect(playlistBox_, nullptr, FALSE);
        EnableWindow(removeButton_, TRUE);
        break;
    }
}

void MainWindow::AddFilesDialog() {
    IFileOpenDialog* dialog = nullptr;
    HRESULT result = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&dialog));
    if (FAILED(result)) {
        ShowError(ui::HResultMessage(result));
        return;
    }

    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST |
        FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR);
    dialog->SetTitle(L"添加音乐");
    const COMDLG_FILTERSPEC filters[] = {
        { L"所有音视频格式", L"*.mp3;*.mp2;*.mp1;*.mpa;*.mpga;*.wav;*.wave;*.flac;*.wma;*.m4a;*.m4b;*.m4r;*.aac;*.aif;*.aiff;*.aifc;*.ogg;*.oga;*.opus;*.spx;*.ape;*.mac;*.wv;*.tta;*.tak;*.alac;*.ac3;*.ec3;*.dts;*.dtshd;*.amr;*.awb;*.au;*.snd;*.voc;*.ra;*.ram;*.rm;*.rma;*.mpc;*.mpp;*.mp+;*.mid;*.midi;*.rmi;*.dsf;*.dff;*.mp4;*.3gp;*.3g2;*.avi;*.mkv;*.mov;*.wmv;*.mpg;*.mpeg;*.m4v;*.ts;*.m2ts;*.vob;*.webm;*.flv;*.rmvb;*.asf;*.ogv" },
        { L"所有文件", L"*.*" }
    };
    dialog->SetFileTypes(2, filters);
    dialog->SetFileTypeIndex(1);

    result = dialog->Show(hwnd_);
    if (SUCCEEDED(result)) {
        IShellItemArray* items = nullptr;
        result = dialog->GetResults(&items);
        std::vector<std::wstring> paths;
        if (SUCCEEDED(result)) {
            DWORD count = 0;
            items->GetCount(&count);
            for (DWORD index = 0; index < count; ++index) {
                IShellItem* item = nullptr;
                if (SUCCEEDED(items->GetItemAt(index, &item))) {
                    wchar_t* path = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path != nullptr) {
                        paths.emplace_back(path);
                        CoTaskMemFree(path);
                    }
                    item->Release();
                }
            }
            items->Release();
        }
        AddAudioFiles(paths);
    } else if (result != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        ShowError(ui::HResultMessage(result));
    }
    dialog->Release();
}

void MainWindow::AddFolderDialog() {
    IFileOpenDialog* dialog = nullptr;
    HRESULT result = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&dialog));
    if (FAILED(result)) {
        ShowError(ui::HResultMessage(result));
        return;
    }
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR);
    dialog->SetTitle(L"选择包含音乐的文件夹");

    result = dialog->Show(hwnd_);
    if (SUCCEEDED(result)) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && item != nullptr) {
            wchar_t* path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path != nullptr) {
                std::vector<std::wstring> files;
                if (!CollectFolderFiles(path, files)) {
                    ShowError(L"所选文件夹中存在无法读取的位置，已添加可读取的音乐。");
                }
                AddAudioFiles(files);
                CoTaskMemFree(path);
            }
            item->Release();
        }
    } else if (result != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        ShowError(ui::HResultMessage(result));
    }
    dialog->Release();
}

int MainWindow::AddAudioFiles(const std::vector<std::wstring>& paths) {
    std::vector<std::wstring> existing;
    existing.reserve(paths.size());
    for (const std::wstring& path : paths) {
        if (IsExistingFile(path) && Playlist::IsSupported(path)) {
            existing.push_back(path);
        }
    }
    const int added = playlist_.AddFiles(existing);
    UpdateTrackDurations();
    if (playlist_.CurrentTrack() == nullptr && !playlist_.Tracks().empty()) {
        playlist_.SelectFirst();
        LoadLyrics(playlist_.CurrentTrack());
    }
    RefreshPlaylist(true);
    InvalidateRect(hwnd_, &bottomRect_, FALSE);
    return added;
}

void MainWindow::RemoveSelected() {
    const auto selected = SelectedIds();
    if (selected.empty()) {
        return;
    }
    const bool removedCurrent = std::find(selected.begin(), selected.end(), playlist_.CurrentId()) != selected.end();
    if (removedCurrent) {
        audio_->Stop();
        ResetPlaybackDisplay();
        statusText_ = L"播放已停止";
    }
    playlist_.RemoveIds(selected);
    if (removedCurrent) {
        playlist_.SelectFirst();
        LoadLyrics(playlist_.CurrentTrack());
    }
    RefreshPlaylist(true);
    InvalidateRect(hwnd_, &bottomRect_, FALSE);
}

void MainWindow::ClearPlaylist() {
    if (audio_) {
        audio_->Stop();
    }
    playbackQueue_.Clear();
    playlist_.Clear();
    ResetPlaybackDisplay();
    LoadLyrics(nullptr);
    RefreshPlaylist();
    statusText_ = L"未播放";
    InvalidateRect(hwnd_, &bottomRect_, FALSE);
}

void MainWindow::SortByName() {
    settings_.playlistSortColumn = static_cast<int>(PlaylistColumn::Title);
    settings_.playlistSortAscending = true;
    playlist_.SortByName();
    RefreshPlaylist(true);
    if (playlistWindow_ != nullptr) {
        InvalidateRect(playlistWindow_, nullptr, FALSE);
    }
    InvalidateRect(hwnd_, &bottomRect_, FALSE);
}

void MainWindow::SortByPath() {
    settings_.playlistSortColumn = static_cast<int>(PlaylistColumn::Number);
    settings_.playlistSortAscending = true;
    playlist_.SortByPath();
    RefreshPlaylist(true);
    if (playlistWindow_ != nullptr) {
        InvalidateRect(playlistWindow_, nullptr, FALSE);
    }
    InvalidateRect(hwnd_, &bottomRect_, FALSE);
}

std::vector<std::uint64_t> MainWindow::SelectedIds() const {
    std::vector<std::uint64_t> result;
    if (playlistBox_ == nullptr) {
        return result;
    }
    const int count = static_cast<int>(SendMessageW(playlistBox_, LB_GETSELCOUNT, 0, 0));
    if (count <= 0 || count == LB_ERR) {
        return result;
    }
    std::vector<int> indices(static_cast<size_t>(count));
    const int actual = static_cast<int>(SendMessageW(playlistBox_, LB_GETSELITEMS, count,
        reinterpret_cast<LPARAM>(indices.data())));
    for (int index = 0; index < actual; ++index) {
        const LRESULT id = SendMessageW(playlistBox_, LB_GETITEMDATA, indices[index], 0);
        if (id != LB_ERR) {
            result.push_back(static_cast<std::uint64_t>(id));
        }
    }
    return result;
}

void MainWindow::SelectAllPlaylist() {
    if (playlistBox_ == nullptr) {
        return;
    }
    SendMessageW(playlistBox_, LB_SETSEL, TRUE, static_cast<LPARAM>(-1));
    EnableWindow(removeButton_, !SelectedIds().empty());
}

void MainWindow::ShowPlaylistMenu(POINT screenPoint) {
    POINT client = screenPoint;
    ScreenToClient(playlistBox_, &client);
    const LRESULT hit = SendMessageW(playlistBox_, LB_ITEMFROMPOINT, 0, POINTTOPOINTS(client));
    if (HIWORD(hit) == 0) {
        const int index = static_cast<int>(LOWORD(hit));
        if (SendMessageW(playlistBox_, LB_GETSEL, index, 0) <= 0) {
            SendMessageW(playlistBox_, LB_SETSEL, FALSE, -1);
            SendMessageW(playlistBox_, LB_SETSEL, TRUE, index);
        }
        SendMessageW(playlistBox_, LB_SETCARETINDEX, index, FALSE);
    }

    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }
    AppendMenuW(menu, MF_STRING, IDM_SELECT_ALL, L"全选\tCtrl+A");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_PLAY_SELECTED, L"播放选中");
    AppendMenuW(menu, MF_STRING, IDM_REMOVE_SELECTED, L"移除选中");
    AppendMenuW(menu, MF_STRING, IDM_REMOVE_MISSING, L"移除无效条目");
    AppendMenuW(menu, MF_STRING, IDM_REMOVE_DUPLICATES, L"移除重复歌曲");
    AppendMenuW(menu, MF_STRING, IDM_CLEAR_LIST, L"清空列表");
    AppendMenuW(menu, MF_STRING, IDM_CONVERT_FORMAT, L"转换格式...");
    AppendMenuW(menu, MF_STRING, IDM_BROWSE_FILE, L"浏览文件");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_SORT_NAME, L"按文件名排序");
    AppendMenuW(menu, MF_STRING, IDM_SORT_PATH, L"按完整路径排序");
    AppendMenuW(menu, MF_STRING, IDM_SORT_ARTIST, L"按歌手排序");
    AppendMenuW(menu, MF_STRING, IDM_SORT_ALBUM, L"按专辑排序");
    AppendMenuW(menu, MF_STRING, IDM_SORT_DURATION, L"按时长排序");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_IMPORT_PLAYLIST, L"导入列表（M3U/PLS）...");
    AppendMenuW(menu, MF_STRING, IDM_EXPORT_PLAYLIST, L"导出列表（M3U/PLS）...");
    AppendMenuW(menu, MF_STRING, IDM_LOCATE_CURRENT, L"定位当前播放歌曲");
    const bool selected = !SelectedIds().empty();
    EnableMenuItem(menu, IDM_SELECT_ALL, MF_BYCOMMAND | (playlist_.Tracks().empty() ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(menu, IDM_PLAY_SELECTED, MF_BYCOMMAND | (selected ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, IDM_REMOVE_SELECTED, MF_BYCOMMAND | (selected ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, IDM_CONVERT_FORMAT, MF_BYCOMMAND | (selected ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, IDM_BROWSE_FILE, MF_BYCOMMAND | (selected ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, IDM_CLEAR_LIST, MF_BYCOMMAND | (playlist_.Tracks().empty() ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(menu, IDM_LOCATE_CURRENT, MF_BYCOMMAND |
        (playlist_.CurrentTrack() != nullptr ? MF_ENABLED : MF_GRAYED));
    const int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
        screenPoint.x, screenPoint.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
    if (command != 0) {
        ExecutePlaylistCommand(command);
    }
}

void MainWindow::UpdatePlaylistTooltip(int item) {
    if (tooltip_ == nullptr || playlistBox_ == nullptr) {
        return;
    }
    KillTimer(hwnd_, IDT_TRACK_TOOLTIP);
    pendingTrackTooltipItem_ = -1;
    if (!settings_.trackInfoPopup) {
        item = -1;
    }
    TOOLINFOW tool{ sizeof(tool) };
    tool.uFlags = TTF_IDISHWND | TTF_TRACK | TTF_ABSOLUTE;
    tool.hwnd = hwnd_;
    tool.uId = reinterpret_cast<UINT_PTR>(playlistBox_);
    tool.lpszText = LPSTR_TEXTCALLBACKW;
    if (trackTooltipActive_) {
        SendMessageW(tooltip_, TTM_TRACKACTIVATE, FALSE, reinterpret_cast<LPARAM>(&tool));
        trackTooltipActive_ = false;
    }
    tooltipPlaylistItem_ = -1;
    SendMessageW(tooltip_, TTM_POP, 0, 0);
    if (item < 0) {
        return;
    }

    RECT itemRect{};
    if (SendMessageW(playlistBox_, LB_GETITEMRECT, item, reinterpret_cast<LPARAM>(&itemRect)) == LB_ERR) {
        return;
    }
    pendingTrackTooltipItem_ = item;
    SetTimer(hwnd_, IDT_TRACK_TOOLTIP, 1000, nullptr);
}

void MainWindow::ShowPlaylistTooltip(int item) {
    if (tooltip_ == nullptr || playlistBox_ == nullptr || item < 0 ||
        item != hoveredPlaylistItem_ || !settings_.trackInfoPopup) {
        return;
    }
    TOOLINFOW tool{ sizeof(tool) };
    tool.uFlags = TTF_IDISHWND | TTF_TRACK | TTF_ABSOLUTE;
    tool.hwnd = hwnd_;
    tool.uId = reinterpret_cast<UINT_PTR>(playlistBox_);
    tool.lpszText = LPSTR_TEXTCALLBACKW;

    RECT itemRect{};
    if (SendMessageW(playlistBox_, LB_GETITEMRECT, item, reinterpret_cast<LPARAM>(&itemRect)) == LB_ERR) {
        return;
    }
    tooltipPlaylistItem_ = item;
    SendMessageW(tooltip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&tool));
    SendMessageW(tooltip_, TTM_TRACKACTIVATE, TRUE, reinterpret_cast<LPARAM>(&tool));
    trackTooltipActive_ = true;

    POINT topLeft{ itemRect.left, itemRect.top };
    POINT bottomRight{ itemRect.right, itemRect.bottom };
    ClientToScreen(playlistBox_, &topLeft);
    ClientToScreen(playlistBox_, &bottomRight);
    PositionTrackTooltip({ topLeft.x, topLeft.y, bottomRight.x, bottomRight.y });
}

void MainWindow::PositionTrackTooltip(const RECT& targetScreen) {
    if (tooltip_ == nullptr) {
        return;
    }
    RECT tip{};
    GetWindowRect(tooltip_, &tip);
    const int tipWidth = Width(tip);
    const int tipHeight = Height(tip);
    const RECT workArea = WorkAreaForMonitor(
        MonitorFromRect(&targetScreen, MONITOR_DEFAULTTONEAREST));
    const int x = std::clamp(targetScreen.left + (Width(targetScreen) - tipWidth) / 2,
        workArea.left, std::max(workArea.left, workArea.right - tipWidth));
    const int y = std::clamp(targetScreen.bottom + ui::Scale(4, dpi_),
        workArea.top, std::max(workArea.top, workArea.bottom - tipHeight));
    SendMessageW(tooltip_, TTM_TRACKPOSITION, 0, MAKELPARAM(x, y));
}

void MainWindow::UpdateTitleTooltip(const POINT& clientPoint) {
    const UINT hovered = PtInRect(&minimizeIconRect_, clientPoint) ? IDC_MINIMIZE_BUTTON
        : PtInRect(&closeIconRect_, clientPoint) ? IDC_CLOSE_BUTTON : 0;
    if (hovered != titleTipPending_) {
        HideTitleTooltip();
        titleTipPending_ = hovered;
        // 停留时间与系统提示框的默认初始延时一致。
        if (hovered != 0 && tooltip_ != nullptr) {
            SetTimer(hwnd_, IDT_TITLE_TOOLTIP, GetDoubleClickTime() * 3 / 4, nullptr);
        }
    }
    if (!titleTipTracking_) {
        TRACKMOUSEEVENT tracking{ sizeof(tracking), TME_LEAVE, hwnd_, 0 };
        titleTipTracking_ = TrackMouseEvent(&tracking) != FALSE;
    }
}

void MainWindow::HideTitleTooltip() {
    KillTimer(hwnd_, IDT_TITLE_TOOLTIP);
    titleTipPending_ = 0;
    if (titleTipActive_ != 0 && tooltip_ != nullptr) {
        TOOLINFOW tool{ sizeof(tool) };
        tool.uFlags = TTF_TRACK | TTF_ABSOLUTE;
        tool.hwnd = hwnd_;
        tool.uId = titleTipActive_;
        SendMessageW(tooltip_, TTM_TRACKACTIVATE, FALSE, reinterpret_cast<LPARAM>(&tool));
        titleTipActive_ = 0;
    }
}

void MainWindow::ShowTitleTooltip() {
    const UINT id = titleTipPending_;
    const RECT target = id == IDC_MINIMIZE_BUTTON ? minimizeIconRect_
        : id == IDC_CLOSE_BUTTON ? closeIconRect_ : RECT{};
    POINT cursor{};
    GetCursorPos(&cursor);
    ScreenToClient(hwnd_, &cursor);
    if (tooltip_ == nullptr || id == 0 || !PtInRect(&target, cursor)) {
        titleTipPending_ = 0;
        return;
    }
    TOOLINFOW tool{ sizeof(tool) };
    tool.uFlags = TTF_TRACK | TTF_ABSOLUTE;
    tool.hwnd = hwnd_;
    tool.uId = id;
    tool.lpszText = LPSTR_TEXTCALLBACKW;
    SendMessageW(tooltip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&tool));
    SendMessageW(tooltip_, TTM_TRACKACTIVATE, TRUE, reinterpret_cast<LPARAM>(&tool));
    titleTipActive_ = id;
    POINT topLeft{ target.left, target.top };
    POINT bottomRight{ target.right, target.bottom };
    ClientToScreen(hwnd_, &topLeft);
    ClientToScreen(hwnd_, &bottomRight);
    PositionTrackTooltip({ topLeft.x, topLeft.y, bottomRight.x, bottomRight.y });
}

void MainWindow::UpdatePlaylistAddTooltipRect() {
    if (tooltip_ == nullptr || playlistWindow_ == nullptr) {
        return;
    }
    TOOLINFOW tool{ sizeof(tool) };
    tool.uFlags = TTF_SUBCLASS;
    tool.hwnd = playlistWindow_;
    tool.uId = IDC_PLAYLIST_ADD_TOOL;
    tool.rect = RECT{ 0, 0, ui::Scale(22, dpi_), ui::Scale(20, dpi_) };
    tool.lpszText = LPSTR_TEXTCALLBACKW;
    SendMessageW(tooltip_, TTM_SETTOOLINFOW, 0, reinterpret_cast<LPARAM>(&tool));
    TOOLINFOW searchTool{ sizeof(searchTool) };
    searchTool.uFlags = TTF_SUBCLASS;
    searchTool.hwnd = playlistWindow_;
    searchTool.uId = IDC_PLAYLIST_SEARCH_TOOL;
    searchTool.rect = RECT{ ui::Scale(22, dpi_), 0, ui::Scale(44, dpi_), ui::Scale(20, dpi_) };
    searchTool.lpszText = LPSTR_TEXTCALLBACKW;
    SendMessageW(tooltip_, TTM_SETTOOLINFOW, 0, reinterpret_cast<LPARAM>(&searchTool));
    TOOLINFOW infoTool{ sizeof(infoTool) };
    infoTool.uFlags = TTF_SUBCLASS;
    infoTool.hwnd = playlistWindow_;
    infoTool.uId = IDC_PLAYLIST_INFO_TOOL;
    infoTool.rect = RECT{ ui::Scale(44, dpi_), 0, ui::Scale(70, dpi_), ui::Scale(20, dpi_) };
    infoTool.lpszText = LPSTR_TEXTCALLBACKW;
    SendMessageW(tooltip_, TTM_SETTOOLINFOW, 0, reinterpret_cast<LPARAM>(&infoTool));
}

void MainWindow::OnPlaylistSearchChanged() {
    if (searchCombo_ == nullptr) {
        return;
    }
    wchar_t buffer[256]{};
    GetWindowTextW(searchCombo_, buffer, _countof(buffer));
    playlistSearch_ = buffer;
    // 真正过滤列表：只保留标题或路径包含关键字的曲目。
    RefreshPlaylist(false);
    if (playlistSearch_.empty() || playlistBox_ == nullptr) {
        return;
    }
    const int count = static_cast<int>(SendMessageW(playlistBox_, LB_GETCOUNT, 0, 0));
    if (count <= 0) {
        return;
    }
    SendMessageW(playlistBox_, LB_SETSEL, FALSE, static_cast<LPARAM>(-1));
    SendMessageW(playlistBox_, LB_SETSEL, TRUE, 0);
    SendMessageW(playlistBox_, LB_SETCARETINDEX, 0, FALSE);
    SetPlaylistTopIndex(0);
}

INT_PTR CALLBACK MainWindow::SearchDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(dialog, DWLP_USER));
    switch (message) {
    case WM_INITDIALOG: {
        self = reinterpret_cast<MainWindow*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        self->searchDialog_ = dialog;
        ApplyPlayerDialogIcon(dialog);
        self->searchCombo_ = GetDlgItem(dialog, IDC_SEARCH_TEXT);
        if (self->searchCombo_ != nullptr) {
            for (const std::wstring& term : self->searchHistory_) {
                SendMessageW(self->searchCombo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(term.c_str()));
            }
            COMBOBOXINFO info{ sizeof(info) };
            if (GetComboBoxInfo(self->searchCombo_, &info) && info.hwndItem != nullptr) {
                SendMessageW(info.hwndItem, EM_SETCUEBANNER, TRUE,
                    reinterpret_cast<LPARAM>(L"输入歌曲名或路径…"));
            }
            SetFocus(self->searchCombo_);
        }
        return FALSE;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wParam);
        const int notification = HIWORD(wParam);
        if (id == IDC_SEARCH_TEXT && notification == CBN_EDITCHANGE && self != nullptr) {
            self->OnPlaylistSearchChanged();
            return TRUE;
        }
        if (id == IDC_SEARCH_ALL && notification == BN_CLICKED && self != nullptr) {
            if (self->playlistBox_ != nullptr) {
                SendMessageW(self->playlistBox_, LB_SETSEL, TRUE, static_cast<LPARAM>(-1));
                EnableWindow(self->removeButton_, !self->SelectedIds().empty());
            }
            // 标记完成后关闭快速定位窗口。
            self->ClosePlaylistSearchPopup();
            return TRUE;
        }
        if (id == IDCANCEL) {
            if (self != nullptr) {
                self->ClosePlaylistSearchPopup();
            }
            return TRUE;
        }
        break;
    }
    case WM_CLOSE:
        if (self != nullptr) {
            self->ClosePlaylistSearchPopup();
        }
        return TRUE;
    case WM_NCDESTROY:
        if (self != nullptr) {
            self->searchDialog_ = nullptr;
            self->searchCombo_ = nullptr;
            self->playlistSearchActive_ = false;
        }
        break;
    default:
        break;
    }
    return FALSE;
}

void MainWindow::OpenPlaylistSearchPopup() {
    if (searchDialog_ != nullptr && IsWindow(searchDialog_)) {
        ShowWindow(searchDialog_, SW_SHOW);
        if (searchCombo_ != nullptr) {
            SetFocus(searchCombo_);
        }
        return;
    }
    playlistSearchActive_ = true;
    searchDialog_ = CreateDialogParamW(instance_, MAKEINTRESOURCEW(IDD_SEARCH_DIALOG), hwnd_,
        SearchDialogProc, reinterpret_cast<LPARAM>(this));
    if (searchDialog_ == nullptr) {
        playlistSearchActive_ = false;
        return;
    }

    // 固定出现在播放列表窗口内部（标题栏下方的列表区域），每次打开位置一致。
    RECT anchor{};
    if (playlistWindow_ != nullptr && IsWindowVisible(playlistWindow_)) {
        GetWindowRect(playlistWindow_, &anchor);
    } else {
        GetWindowRect(hwnd_, &anchor);
    }
    RECT dialogRect{};
    GetWindowRect(searchDialog_, &dialogRect);
    const int width = Width(dialogRect);
    const int height = Height(dialogRect);
    HMONITOR monitor = MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo{ sizeof(monitorInfo) };
    RECT workArea = anchor;
    if (GetMonitorInfoW(monitor, &monitorInfo)) {
        workArea = monitorInfo.rcWork;
    }
    const int workLeft = static_cast<int>(workArea.left);
    const int workTop = static_cast<int>(workArea.top);
    const int workRight = static_cast<int>(workArea.right);
    const int workBottom = static_cast<int>(workArea.bottom);
    const int margin = ui::Scale(6, dpi_);
    int x = static_cast<int>(anchor.left) + ui::Scale(8, dpi_);
    int y = static_cast<int>(anchor.top) + ui::Scale(22, dpi_) + ui::Scale(50, dpi_);
    if (x + width > static_cast<int>(anchor.right) - margin) {
        x = static_cast<int>(anchor.right) - margin - width;
    }
    if (y + height > static_cast<int>(anchor.bottom) - margin) {
        y = static_cast<int>(anchor.bottom) - margin - height;
    }
    x = std::max(x, static_cast<int>(anchor.left) + margin);
    y = std::max(y, static_cast<int>(anchor.top) + margin);
    x = std::clamp(x, workLeft, std::max(workLeft, workRight - width));
    y = std::clamp(y, workTop, std::max(workTop, workBottom - height));
    SetWindowPos(searchDialog_, HWND_TOP, x, y, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
    if (searchCombo_ != nullptr) {
        SetFocus(searchCombo_);
        SendMessageW(searchCombo_, EM_SETSEL, 0, static_cast<LPARAM>(-1));
    }
}

void MainWindow::ClosePlaylistSearchPopup() {
    if (!playlistSearchActive_ && searchDialog_ == nullptr) {
        return;
    }
    if (searchCombo_ != nullptr) {
        wchar_t buffer[256]{};
        GetWindowTextW(searchCombo_, buffer, _countof(buffer));
        const std::wstring term = buffer;
        if (!term.empty()) {
            searchHistory_.erase(std::remove(searchHistory_.begin(), searchHistory_.end(), term),
                searchHistory_.end());
            searchHistory_.insert(searchHistory_.begin(), term);
            if (searchHistory_.size() > 8) {
                searchHistory_.resize(8);
            }
        }
    }
    HWND dialog = searchDialog_;
    playlistSearchActive_ = false;
    searchDialog_ = nullptr;
    searchCombo_ = nullptr;
    playlistSearch_.clear();
    if (dialog != nullptr && IsWindow(dialog)) {
        DestroyWindow(dialog);
    }
    if (playlistBox_ != nullptr) {
        RefreshPlaylist(false);
    }
    if (playlistWindow_ != nullptr) {
        InvalidateRect(playlistWindow_, nullptr, FALSE);
    }
}

void MainWindow::TogglePlaylistSearch() {
    if (playlistSearchActive_) {
        ClosePlaylistSearchPopup();
    } else {
        OpenPlaylistSearchPopup();
    }
}

INT_PTR CALLBACK MainWindow::LyricsSearchDialogProc(HWND dialog, UINT message, WPARAM wParam,
    LPARAM lParam) {
    auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(dialog, DWLP_USER));
    switch (message) {
    case WM_INITDIALOG: {
        self = reinterpret_cast<MainWindow*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        self->lyricsSearchDialog_ = dialog;
        self->lyricsSearchEdit_ = GetDlgItem(dialog, IDC_LYRICS_SEARCH_TEXT);
        self->lyricsSearchList_ = GetDlgItem(dialog, IDC_LYRICS_SEARCH_LIST);
        ApplyPlayerDialogIcon(dialog);
        // 预填“歌名 歌手”，直接回车或点搜索即可得到候选。
        std::wstring keyword;
        if (const AudioTrack* track = self->playlist_.CurrentTrack()) {
            keyword = track->title;
            if (!track->artist.empty()) {
                keyword += keyword.empty() ? track->artist : L" " + track->artist;
            }
            if (keyword.empty()) {
                keyword = track->DisplayName();
            }
        }
        if (self->lyricsSearchEdit_ != nullptr) {
            SetWindowTextW(self->lyricsSearchEdit_, keyword.c_str());
            SendMessageW(self->lyricsSearchEdit_, EM_SETSEL, 0, static_cast<LPARAM>(-1));
            SetFocus(self->lyricsSearchEdit_);
        }
        return FALSE;
    }
    case WM_COMMAND: {
        if (self == nullptr) {
            break;
        }
        const int id = LOWORD(wParam);
        const int notification = HIWORD(wParam);
        if (id == IDC_LYRICS_SEARCH_GO && notification == BN_CLICKED) {
            self->StartLyricsSearch();
            return TRUE;
        }
        if (id == IDC_LYRICS_SEARCH_LIST && notification == LBN_DBLCLK) {
            self->ApplyLyricsSearchSelection();
            return TRUE;
        }
        if (id == IDOK) {
            // 光标仍在输入框时，回车视为“开始搜索”。
            if (GetFocus() == self->lyricsSearchEdit_) {
                self->StartLyricsSearch();
            } else {
                self->ApplyLyricsSearchSelection();
            }
            return TRUE;
        }
        if (id == IDCANCEL || id == IDCLOSE) {
            self->CloseLyricsSearchDialog();
            return TRUE;
        }
        break;
    }
    case WM_CTLCOLORDLG: {
        const HDC dc = reinterpret_cast<HDC>(wParam);
        SetDCBrushColor(dc, self != nullptr ? self->SkinPalette().bodyBottom : RGB(12, 24, 38));
        return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
    }
    case WM_ERASEBKGND: {
        const HDC dc = reinterpret_cast<HDC>(wParam);
        RECT client{};
        GetClientRect(dialog, &client);
        const COLORREF color = self != nullptr ? self->SkinPalette().bodyBottom : RGB(12, 24, 38);
        const HBRUSH brush = CreateSolidBrush(color);
        FillRect(dc, &client, brush);
        DeleteObject(brush);
        return TRUE;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        const HDC dc = reinterpret_cast<HDC>(wParam);
        const COLORREF area = self != nullptr ? self->SkinPalette().bodyTop : RGB(22, 44, 64);
        SetTextColor(dc, self != nullptr ? self->SkinPalette().text : RGB(224, 244, 255));
        SetBkColor(dc, area);
        SetDCBrushColor(dc, area);
        return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        const HDC dc = reinterpret_cast<HDC>(wParam);
        const COLORREF area = self != nullptr ? self->SkinPalette().bodyBottom : RGB(12, 24, 38);
        const HWND control = reinterpret_cast<HWND>(lParam);
        const bool hint = control != nullptr &&
            control == GetDlgItem(dialog, IDC_LYRICS_SEARCH_STATUS);
        SetTextColor(dc, self == nullptr ? RGB(224, 244, 255) :
            (hint ? self->SkinPalette().muted : self->SkinPalette().text));
        SetBkColor(dc, area);
        SetBkMode(dc, TRANSPARENT);
        SetDCBrushColor(dc, area);
        return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
    }
    case WM_CLOSE:
        if (self != nullptr) {
            self->CloseLyricsSearchDialog();
        }
        return TRUE;
    case WM_NCDESTROY:
        if (self != nullptr) {
            self->lyricsSearchDialog_ = nullptr;
            self->lyricsSearchEdit_ = nullptr;
            self->lyricsSearchList_ = nullptr;
        }
        break;
    default:
        break;
    }
    return FALSE;
}

void MainWindow::OpenLyricsSearchDialog() {
    if (lyricsSearchDialog_ != nullptr && IsWindow(lyricsSearchDialog_)) {
        SetForegroundWindow(lyricsSearchDialog_);
        if (lyricsSearchEdit_ != nullptr) {
            SetFocus(lyricsSearchEdit_);
            SendMessageW(lyricsSearchEdit_, EM_SETSEL, 0, static_cast<LPARAM>(-1));
        }
        return;
    }
    if (!onlineLyricsWorker_ || closing_) {
        return;
    }
    lyricsSearchCandidates_.clear();
    lyricsSearchQuery_.clear();
    lyricsSearchAttemptIndex_ = -1;
    lyricsSearchAutoSkip_ = 0;
    if (CreateDialogParamW(instance_, MAKEINTRESOURCEW(IDD_LYRICS_SEARCH_DIALOG), hwnd_,
            LyricsSearchDialogProc, reinterpret_cast<LPARAM>(this)) == nullptr) {
        return;
    }
    // 居中显示在主窗口上方，并限制在当前显示器工作区内。
    RECT anchor{};
    GetWindowRect(hwnd_, &anchor);
    RECT dialogRect{};
    GetWindowRect(lyricsSearchDialog_, &dialogRect);
    const int width = Width(dialogRect);
    const int height = Height(dialogRect);
    HMONITOR monitor = MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo{ sizeof(monitorInfo) };
    RECT workArea = anchor;
    if (GetMonitorInfoW(monitor, &monitorInfo)) {
        workArea = monitorInfo.rcWork;
    }
    int x = static_cast<int>(anchor.left) + (Width(anchor) - width) / 2;
    int y = static_cast<int>(anchor.top) + (Height(anchor) - height) / 2;
    x = std::clamp(x, static_cast<int>(workArea.left),
        (std::max)(static_cast<int>(workArea.left), static_cast<int>(workArea.right) - width));
    y = std::clamp(y, static_cast<int>(workArea.top),
        (std::max)(static_cast<int>(workArea.top), static_cast<int>(workArea.bottom) - height));
    SetWindowPos(lyricsSearchDialog_, HWND_TOP, x, y, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
    if (lyricsSearchEdit_ != nullptr) {
        SetFocus(lyricsSearchEdit_);
        SendMessageW(lyricsSearchEdit_, EM_SETSEL, 0, static_cast<LPARAM>(-1));
    }
}

void MainWindow::CloseLyricsSearchDialog() {
    HWND dialog = lyricsSearchDialog_;
    lyricsSearchDialog_ = nullptr;
    lyricsSearchEdit_ = nullptr;
    lyricsSearchList_ = nullptr;
    lyricsSearchCandidates_.clear();
    lyricsSearchQuery_.clear();
    lyricsSearchAttemptIndex_ = -1;
    lyricsSearchAutoSkip_ = 0;
    if (dialog != nullptr && IsWindow(dialog)) {
        DestroyWindow(dialog);
    }
}

void MainWindow::StartLyricsSearch() {
    if (!onlineLyricsWorker_ || lyricsSearchEdit_ == nullptr) {
        return;
    }
    wchar_t buffer[256]{};
    GetWindowTextW(lyricsSearchEdit_, buffer, _countof(buffer));
    std::wstring query = buffer;
    const auto begin = std::find_if_not(query.begin(), query.end(),
        [](wchar_t character) { return std::iswspace(character) != 0; });
    const auto end = std::find_if_not(query.rbegin(), query.rend(),
        [](wchar_t character) { return std::iswspace(character) != 0; }).base();
    if (begin >= end) {
        SetDlgItemTextW(lyricsSearchDialog_, IDC_LYRICS_SEARCH_STATUS, L"请输入歌曲名或歌手");
        return;
    }
    query = std::wstring(begin, end);
    lyricsSearchQuery_ = query;
    lyricsSearchCandidates_.clear();
    lyricsSearchAttemptIndex_ = -1;
    lyricsSearchAutoSkip_ = 0;
    if (lyricsSearchList_ != nullptr) {
        SendMessageW(lyricsSearchList_, LB_RESETCONTENT, 0, 0);
    }
    SetDlgItemTextW(lyricsSearchDialog_, IDC_LYRICS_SEARCH_STATUS, L"正在搜索…");
    onlineLyricsWorker_->Search(query);
}

void MainWindow::ApplyLyricsSearchSelection() {
    if (lyricsSearchList_ == nullptr || lyricsSearchDialog_ == nullptr) {
        return;
    }
    const int index = static_cast<int>(SendMessageW(lyricsSearchList_, LB_GETCURSEL, 0, 0));
    if (index < 0 || static_cast<std::size_t>(index) >= lyricsSearchCandidates_.size()) {
        SetDlgItemTextW(lyricsSearchDialog_, IDC_LYRICS_SEARCH_STATUS, L"请先在列表中选中一首歌曲");
        return;
    }
    const AudioTrack* track = playlist_.CurrentTrack();
    if (track == nullptr) {
        SetDlgItemTextW(lyricsSearchDialog_, IDC_LYRICS_SEARCH_STATUS, L"当前没有播放的歌曲");
        return;
    }
    if (!onlineLyricsWorker_) {
        return;
    }
    lyricsSearchAttemptIndex_ = index;
    lyricsSearchAutoSkip_ = 0;
    onlineLyricsWorker_->RequestById(track->id, track->filePath,
        lyricsSearchCandidates_[static_cast<std::size_t>(index)].id);
    SetDlgItemTextW(lyricsSearchDialog_, IDC_LYRICS_SEARCH_STATUS, L"正在下载所选歌词…");
}

void MainWindow::TryNextLyricsCandidate() {
    if (!onlineLyricsWorker_ || lyricsSearchDialog_ == nullptr ||
        !IsWindow(lyricsSearchDialog_) || lyricsSearchList_ == nullptr) {
        return;
    }
    const AudioTrack* track = playlist_.CurrentTrack();
    if (track == nullptr) {
        return;
    }
    // 限制连续跳过的数量，避免整页都没有歌词时长时间占用网络。
    constexpr int kMaxAutoSkip = 8;
    const int count = static_cast<int>(SendMessageW(lyricsSearchList_, LB_GETCOUNT, 0, 0));
    const int next = lyricsSearchAttemptIndex_ + 1;
    if (next < 0 || next >= count || next >= static_cast<int>(lyricsSearchCandidates_.size())) {
        SetDlgItemTextW(lyricsSearchDialog_, IDC_LYRICS_SEARCH_STATUS,
            L"该歌曲暂无可用歌词，列表中也已没有更多候选，请换个关键字");
        return;
    }
    if (lyricsSearchAutoSkip_ >= kMaxAutoSkip) {
        SetDlgItemTextW(lyricsSearchDialog_, IDC_LYRICS_SEARCH_STATUS,
            L"连续多首都未找到歌词，请换个关键字或选择其它结果");
        return;
    }
    ++lyricsSearchAutoSkip_;
    lyricsSearchAttemptIndex_ = next;
    SendMessageW(lyricsSearchList_, LB_SETCURSEL, next, 0);
    const std::wstring status = L"该歌曲暂无歌词，正在自动尝试下一首（" +
        std::to_wstring(lyricsSearchAutoSkip_) + L"/" + std::to_wstring(kMaxAutoSkip) + L"）…";
    SetDlgItemTextW(lyricsSearchDialog_, IDC_LYRICS_SEARCH_STATUS, status.c_str());
    onlineLyricsWorker_->RequestById(track->id, track->filePath,
        lyricsSearchCandidates_[static_cast<std::size_t>(next)].id);
}

void MainWindow::RemoveMissingEntries() {
    std::vector<std::uint64_t> missing;
    for (const AudioTrack& track : playlist_.Tracks()) {
        if (GetFileAttributesW(track.filePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
            missing.push_back(track.id);
        }
    }
    if (missing.empty()) {
        statusText_ = L"没有发现无效条目";
        InvalidateRect(hwnd_, &bottomRect_, FALSE);
        return;
    }
    const bool removedCurrent = std::find(missing.begin(), missing.end(), playlist_.CurrentId()) != missing.end();
    if (removedCurrent) {
        if (audio_) {
            audio_->Stop();
        }
        ResetPlaybackDisplay();
        statusText_ = L"播放已停止";
    }
    playlist_.RemoveIds(missing);
    if (removedCurrent) {
        playlist_.SelectFirst();
        LoadLyrics(playlist_.CurrentTrack());
    }
    RefreshPlaylist(true);
    statusText_ = L"已移除 " + std::to_wstring(missing.size()) + L" 个无效条目";
    InvalidateRect(hwnd_, &bottomRect_, FALSE);
}

void MainWindow::RemoveDuplicateEntries() {
    std::vector<std::uint64_t> duplicates;
    std::unordered_set<std::wstring> seen;
    for (const AudioTrack& track : playlist_.Tracks()) {
        std::wstring key = track.filePath;
        std::transform(key.begin(), key.end(), key.begin(),
            [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
        if (!seen.insert(std::move(key)).second) {
            duplicates.push_back(track.id);
        }
    }
    if (duplicates.empty()) {
        statusText_ = L"没有发现重复条目";
        InvalidateRect(hwnd_, &bottomRect_, FALSE);
        return;
    }
    const bool removedCurrent =
        std::find(duplicates.begin(), duplicates.end(), playlist_.CurrentId()) != duplicates.end();
    if (removedCurrent) {
        if (audio_) {
            audio_->Stop();
        }
        ResetPlaybackDisplay();
        statusText_ = L"播放已停止";
    }
    playlist_.RemoveIds(duplicates);
    if (removedCurrent) {
        playlist_.SelectFirst();
        LoadLyrics(playlist_.CurrentTrack());
    }
    RefreshPlaylist(true);
    statusText_ = L"已移除 " + std::to_wstring(duplicates.size()) + L" 个重复条目";
    InvalidateRect(hwnd_, &bottomRect_, FALSE);
}

namespace {
// 读取歌词文本：优先 UTF-8，其次 GB18030，最后系统 ANSI。
std::wstring ReadLyricsText(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return {};
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(file);
        return {};
    }
    std::vector<char> bytes(static_cast<std::size_t>(size.QuadPart));
    DWORD total = 0;
    while (total < bytes.size()) {
        DWORD read = 0;
        if (!ReadFile(file, bytes.data() + total, static_cast<DWORD>(bytes.size() - total),
            &read, nullptr) || read == 0) {
            break;
        }
        total += read;
    }
    CloseHandle(file);
    bytes.resize(total);
    std::size_t offset = bytes.size() >= 3 &&
        static_cast<unsigned char>(bytes[0]) == 0xEF &&
        static_cast<unsigned char>(bytes[1]) == 0xBB &&
        static_cast<unsigned char>(bytes[2]) == 0xBF ? 3 : 0;
    const char* data = bytes.data() + offset;
    const int length = static_cast<int>(bytes.size() - offset);
    if (length <= 0) {
        return {};
    }
    const auto decode = [data, length](UINT codePage, DWORD flags) -> std::wstring {
        const int count = MultiByteToWideChar(codePage, flags, data, length, nullptr, 0);
        if (count <= 0) {
            return {};
        }
        std::wstring text(static_cast<std::size_t>(count), L'\0');
        if (MultiByteToWideChar(codePage, flags, data, length, text.data(), count) != count) {
            return {};
        }
        return text;
    };
    std::wstring text = decode(CP_UTF8, MB_ERR_INVALID_CHARS);
    if (text.empty()) {
        text = decode(54936, 0);
    }
    if (text.empty()) {
        text = decode(CP_ACP, 0);
    }
    return text;
}

// 以 UTF-8（带 BOM）保存歌词文本。
bool WriteLyricsText(const std::wstring& path, const std::wstring& text) {
    const int count = WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
        static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (count < 0) {
        return false;
    }
    std::string bytes(static_cast<std::size_t>(count), '\0');
    if (count > 0) {
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
            bytes.data(), count, nullptr, nullptr);
    }
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    const unsigned char bom[3] = { 0xEF, 0xBB, 0xBF };
    DWORD written = 0;
    const bool bomWritten = WriteFile(file, bom, sizeof(bom), &written, nullptr) != FALSE;
    const bool bodyWritten = bytes.empty() ||
        (WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) != FALSE);
    CloseHandle(file);
    return bomWritten && bodyWritten;
}
} // namespace

void MainWindow::ToggleLyricsEditor() {
    if (lyricsEditor_ != nullptr) {
        CloseLyricsEditor(false);
        return;
    }
    if (lyricsWindow_ == nullptr) {
        return;
    }
    const AudioTrack* track = playlist_.CurrentTrack();
    if (track == nullptr) {
        MessageBoxW(lyricsWindow_, L"请先播放一首歌曲。", L"编辑歌词", MB_OK | MB_ICONINFORMATION);
        return;
    }
    lyricsEditorPath_ = LrcReader::LrcPathForTrack(track->filePath);
    const std::wstring text = ReadLyricsText(lyricsEditorPath_);
    // 歌词窗口过小时编辑框几乎不可见，进入编辑前先保证可用尺寸。
    RECT windowRect{};
    GetWindowRect(lyricsWindow_, &windowRect);
    const int minWidth = static_cast<int>(ui::Scale(280, dpi_));
    const int minHeight = static_cast<int>(ui::Scale(180, dpi_));
    const int currentWidth = windowRect.right - windowRect.left;
    const int currentHeight = windowRect.bottom - windowRect.top;
    if (currentWidth < minWidth || currentHeight < minHeight) {
        SetWindowPos(lyricsWindow_, nullptr, 0, 0, (std::max)(currentWidth, minWidth),
            (std::max)(currentHeight, minHeight),
            SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    RECT client{};
    GetClientRect(lyricsWindow_, &client);
    const int top = static_cast<int>(ui::Scale(42, dpi_));
    lyricsEditor_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", text.c_str(),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL |
        ES_WANTRETURN | ES_NOHIDESEL,
        static_cast<int>(ui::Scale(6, dpi_)), top,
        static_cast<int>(std::max(0L, client.right - static_cast<LONG>(ui::Scale(12, dpi_)))),
        static_cast<int>(std::max(0L, client.bottom - static_cast<LONG>(top + ui::Scale(6, dpi_)))),
        lyricsWindow_, nullptr, instance_, nullptr);
    if (lyricsEditor_ == nullptr) {
        lyricsEditorPath_.clear();
        return;
    }
    SendMessageW(lyricsEditor_, WM_SETFONT, reinterpret_cast<WPARAM>(normalFont_), TRUE);
    SendMessageW(lyricsEditor_, EM_SETMODIFY, FALSE, 0);
    SetPropW(lyricsEditor_, LyricsEditorSelfProperty, this);
    SetPropW(lyricsEditor_, LyricsEditorPreviousProcProperty,
        reinterpret_cast<HANDLE>(GetWindowLongPtrW(lyricsEditor_, GWLP_WNDPROC)));
    SetWindowLongPtrW(lyricsEditor_, GWLP_WNDPROC,
        reinterpret_cast<LONG_PTR>(&LyricsEditorProc));
    SetWindowTextW(lyricsWindow_, L"歌词编辑（Ctrl+S 保存，Esc 取消）");
    // 歌词窗口默认不抢焦点，进入编辑时主动激活，确保编辑框可以键入。
    SetForegroundWindow(lyricsWindow_);
    SetFocus(lyricsEditor_);
    InvalidateRect(lyricsWindow_, nullptr, FALSE);
}

void MainWindow::SaveLyricsEditor() {
    if (lyricsEditor_ == nullptr) {
        return;
    }
    const int length = GetWindowTextLengthW(lyricsEditor_);
    std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
    if (length > 0) {
        GetWindowTextW(lyricsEditor_, text.data(), length + 1);
    }
    text.resize(static_cast<std::size_t>(length));
    if (!WriteLyricsText(lyricsEditorPath_, text)) {
        MessageBoxW(lyricsWindow_, L"无法保存歌词文件，请检查文件是否被占用。", L"编辑歌词",
            MB_OK | MB_ICONERROR);
        return;
    }
    SendMessageW(lyricsEditor_, EM_SETMODIFY, FALSE, 0);
    CloseLyricsEditor(true);
}

void MainWindow::CloseLyricsEditor(bool reloadLyrics) {
    if (lyricsEditor_ != nullptr &&
        SendMessageW(lyricsEditor_, EM_GETMODIFY, 0, 0) != 0) {
        // 有未保存的修改时先询问，避免直接丢弃编辑内容。
        const int answer = MessageBoxW(lyricsWindow_, L"歌词已修改，是否保存？", L"编辑歌词",
            MB_YESNOCANCEL | MB_ICONQUESTION);
        if (answer == IDCANCEL) {
            SetFocus(lyricsEditor_);
            return;
        }
        if (answer == IDYES) {
            const int length = GetWindowTextLengthW(lyricsEditor_);
            std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
            if (length > 0) {
                GetWindowTextW(lyricsEditor_, text.data(), length + 1);
            }
            text.resize(static_cast<std::size_t>(length));
            if (!WriteLyricsText(lyricsEditorPath_, text)) {
                MessageBoxW(lyricsWindow_, L"无法保存歌词文件，请检查文件是否被占用。", L"编辑歌词",
                    MB_OK | MB_ICONERROR);
                return;
            }
            reloadLyrics = true;
        }
    }
    if (lyricsEditor_ != nullptr) {
        RemovePropW(lyricsEditor_, LyricsEditorPreviousProcProperty);
        RemovePropW(lyricsEditor_, LyricsEditorSelfProperty);
        DestroyWindow(lyricsEditor_);
        lyricsEditor_ = nullptr;
    }
    lyricsEditorPath_.clear();
    if (lyricsWindow_ != nullptr) {
        SetWindowTextW(lyricsWindow_, L"歌词");
        InvalidateRect(lyricsWindow_, nullptr, FALSE);
    }
    if (reloadLyrics) {
        if (const AudioTrack* track = playlist_.CurrentTrack()) {
            LoadLyrics(track);
            UpdateLyrics(positionSeconds_);
        }
    } else if (hwnd_ != nullptr) {
        SetFocus(hwnd_);
    }
}

LRESULT CALLBACK MainWindow::LyricsEditorProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    MainWindow* self = static_cast<MainWindow*>(GetPropW(hwnd, LyricsEditorSelfProperty));
    if (self != nullptr && message == WM_KEYDOWN) {
        if (wParam == 'S' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            self->SaveLyricsEditor();
            return 0;
        }
        if (wParam == VK_ESCAPE) {
            self->CloseLyricsEditor(false);
            return 0;
        }
    }
    const auto previous = reinterpret_cast<WNDPROC>(GetPropW(hwnd, LyricsEditorPreviousProcProperty));
    return CallWindowProcW(previous != nullptr ? previous : DefWindowProcW, hwnd, message, wParam, lParam);
}

std::array<RECT, 6> MainWindow::LyricsEditorButtonRects() const {
    std::array<RECT, 6> rects{};
    if (lyricsWindow_ == nullptr) {
        return rects;
    }
    RECT client{};
    GetClientRect(lyricsWindow_, &client);
    const int margin = static_cast<int>(ui::Scale(6, dpi_));
    const int gap = static_cast<int>(ui::Scale(3, dpi_));
    const int top = static_cast<int>(ui::Scale(20, dpi_));
    const int height = static_cast<int>(ui::Scale(22, dpi_));
    const double weights[6] = { 0.9, 0.9, 1.6, 0.8, 0.8, 0.8 };
    double totalWeight = 0.0;
    for (const double weight : weights) {
        totalWeight += weight;
    }
    const int available = std::max(0L, client.right - 2L * margin - 5L * gap);
    int x = margin;
    for (int index = 0; index < 6; ++index) {
        const int width = index == 5 ? std::max(0L, client.right - margin - x) :
            static_cast<int>(std::lround(available * weights[index] / totalWeight));
        rects[static_cast<std::size_t>(index)] = RECT{ x, top, x + width, top + height };
        x += width + gap;
    }
    return rects;
}

void MainWindow::InsertLyricsTimeTag() {
    if (lyricsEditor_ == nullptr) {
        return;
    }
    const int hundredths = static_cast<int>(std::llround(std::max(0.0, positionSeconds_) * 100.0));
    wchar_t tag[32]{};
    swprintf_s(tag, L"[%02d:%02d.%02d]", hundredths / 6000, (hundredths / 100) % 60,
        hundredths % 100);
    SendMessageW(lyricsEditor_, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(tag));
    SetFocus(lyricsEditor_);
}

void MainWindow::SeekBySeconds(double delta) {
    if (!audio_ || !audio_->IsLoaded()) {
        return;
    }
    double duration = audio_->Duration();
    if (duration <= 0.0) {
        duration = durationSeconds_;
    }
    double target = positionSeconds_ + delta;
    if (target < 0.0) {
        target = 0.0;
    }
    if (duration > 0.0 && target > duration) {
        target = duration;
    }
    audio_->Seek(target);
    positionSeconds_ = target;
    lastLyricIndex_ = -2;
    UpdateLyrics(target);
    if (seekSlider_ != nullptr && duration > 0.0) {
        SendMessageW(seekSlider_, TBM_SETPOS, TRUE,
            static_cast<LPARAM>(std::lround(target / duration * SeekRange)));
    }
    UpdateTransportState();
    if (lyricsWindow_ != nullptr) {
        InvalidateRect(lyricsWindow_, nullptr, FALSE);
    }
}

void MainWindow::ExecutePlaylistCommand(int command) {
    switch (command) {
    case IDM_SELECT_ALL:
        SelectAllPlaylist();
        break;
    case IDM_PLAY_SELECTED: {
        const auto selected = SelectedIds();
        if (!selected.empty()) {
            if (const AudioTrack* track = playlist_.FindById(selected.front())) {
                PlayTrack(*track);
            }
        }
        break;
    }
    case IDM_REMOVE_SELECTED: RemoveSelected(); break;
    case IDM_REMOVE_MISSING: RemoveMissingEntries(); break;
    case IDM_REMOVE_DUPLICATES: RemoveDuplicateEntries(); break;
    case IDM_CLEAR_LIST: ClearPlaylist(); break;
    case IDM_SORT_NAME: SortByName(); break;
    case IDM_SORT_PATH: SortByPath(); break;
    case IDM_SORT_ARTIST: SortPlaylistColumn(static_cast<int>(PlaylistColumn::Artist)); break;
    case IDM_SORT_ALBUM: SortPlaylistColumn(static_cast<int>(PlaylistColumn::Album)); break;
    case IDM_SORT_DURATION: SortPlaylistColumn(static_cast<int>(PlaylistColumn::Duration)); break;
    case IDM_IMPORT_PLAYLIST: ImportPlaylistDialog(); break;
    case IDM_EXPORT_PLAYLIST: ExportPlaylistDialog(); break;
    case IDM_LOCATE_CURRENT: FocusCurrentTrack(); break;
    case IDM_NEW_PLAYLIST: CreatePlaylist(); break;
    case IDM_CONVERT_FORMAT: ShowConvertDialog(); break;
    case IDM_BROWSE_FILE: {
        const auto selected = SelectedIds();
        if (selected.empty()) {
            break;
        }
        const AudioTrack* track = playlist_.FindById(selected.front());
        if (track == nullptr) {
            break;
        }
        std::error_code ec;
        if (!std::filesystem::exists(track->filePath, ec)) {
            MessageBoxW(hwnd_, L"文件不存在。", L"浏览文件", MB_OK | MB_ICONWARNING);
            break;
        }
        const std::wstring params = L"/select,\"" + track->filePath + L"\"";
        ShellExecuteW(hwnd_, L"open", L"explorer.exe", params.c_str(), nullptr, SW_SHOWNORMAL);
        break;
    }
    default: break;
    }
}

void MainWindow::ShowConvertDialog() {
    HWND owner = (settingsDialog_ != nullptr && IsWindow(settingsDialog_)) ? settingsDialog_ : hwnd_;
    std::vector<std::wstring> files;
    const auto selected = SelectedIds();
    if (!selected.empty()) {
        for (const std::uint64_t id : selected) {
            if (const AudioTrack* track = playlist_.FindById(id)) {
                files.push_back(track->filePath);
            }
        }
    } else if (const AudioTrack* current = playlist_.CurrentTrack()) {
        files.push_back(current->filePath);
    }
    if (files.empty()) {
        MessageBoxW(owner, L"请先在播放列表中选择要转换格式的音乐。",
            L"格式转换", MB_OK | MB_ICONINFORMATION);
        return;
    }

    auto* ctx = new ConvertDialogContext();
    ctx->inputFiles = std::move(files);
    namespace fs = std::filesystem;
    ctx->outputFolder = fs::path(ctx->inputFiles.front()).parent_path().wstring();

    DialogBoxParamW(instance_, MAKEINTRESOURCEW(IDD_CONVERT_DIALOG), owner,
        ConvertDialogProc, reinterpret_cast<LPARAM>(ctx));

    if (ctx->worker.joinable()) {
        ctx->worker.join();
    }
    delete ctx;
}

void MainWindow::UpdateSeekPreview() {
    if (!audio_ || !audio_->IsLoaded() || audio_->Duration() <= 0.0) {
        return;
    }
    durationSeconds_ = audio_->Duration();
    const int value = static_cast<int>(SendMessageW(seekSlider_, TBM_GETPOS, 0, 0));
    positionSeconds_ = durationSeconds_ * value / SeekRange;
    lastLyricIndex_ = -2;
    UpdateLyrics(positionSeconds_);
    InvalidateRect(hwnd_, &screenRect_, FALSE);
    InvalidateRect(hwnd_, &bottomRect_, FALSE);
}

void MainWindow::CommitSeek() {
    if (!seeking_) {
        return;
    }
    UpdateSeekPreview();
    seeking_ = false;
    if (audio_ && audio_->IsLoaded()) {
        audio_->Seek(positionSeconds_);
    }
    lastLyricIndex_ = -2;
    UpdateLyrics(positionSeconds_);
    UpdateProgress();
}

void MainWindow::UpdateVolumeFromSlider() {
    settings_.volume = static_cast<int>(SendMessageW(volumeSlider_, TBM_GETPOS, 0, 0));
    if (settings_.volume > 0) {
        settings_.isMuted = false;
    }
    ApplyAudioVolume();
    SetWindowTextW(muteButton_, settings_.isMuted ? L"∅" : L"♪");
    InvalidateRect(hwnd_, &bottomRect_, FALSE);
}

void MainWindow::ApplyAudioVolume() {
    if (!audio_) {
        return;
    }
    const int scaled = static_cast<int>(std::lround(settings_.volume * fadeGain_));
    audio_->SetVolume(std::clamp(scaled, 0, 100));
    audio_->SetMuted(settings_.isMuted);
}

void MainWindow::BeginFadeIn() {
    if (!audio_) {
        return;
    }
    if (!settings_.fadeEnabled || settings_.fadeDurationMs <= 0) {
        fadeDirection_ = 0;
        fadeGain_ = 1.0f;
        ApplyAudioVolume();
        return;
    }
    pendingFadeAction_ = PendingFadeAction::None;
    fadeElapsed_ = 0.0;
    fadeGain_ = 0.0f;
    fadeDirection_ = 1;
    ApplyAudioVolume();
}

bool MainWindow::BeginFadeOut(PendingFadeAction action) {
    if (!audio_ || !settings_.fadeEnabled || settings_.fadeDurationMs <= 0) {
        return false;
    }
    pendingFadeAction_ = action;
    fadeElapsed_ = 0.0;
    if (fadeDirection_ < 0) {
        return true;
    }
    fadeDirection_ = -1;
    return true;
}

void MainWindow::UpdateFade() {
    if (!audio_ || fadeDirection_ == 0) {
        return;
    }
    const double fadeSeconds = std::max(0.001,
        static_cast<double>(settings_.fadeDurationMs) / 1000.0);
    fadeElapsed_ += 0.028;
    const double progress = std::clamp(fadeElapsed_ / fadeSeconds, 0.0, 1.0);
    fadeGain_ = static_cast<float>(fadeDirection_ > 0 ? progress : 1.0 - progress);
    ApplyAudioVolume();
    if (progress < 1.0) {
        return;
    }
    fadeDirection_ = 0;
    fadeGain_ = 1.0f;
    const PendingFadeAction action = pendingFadeAction_;
    pendingFadeAction_ = PendingFadeAction::None;
    if (action == PendingFadeAction::Pause) {
        audio_->Pause();
        statusText_ = L"播放已暂停";
        UpdateTransportState();
    } else if (action == PendingFadeAction::Stop) {
        audio_->Stop();
        playbackQueue_.Clear();
        ResetPlaybackDisplay();
        statusText_ = pendingFadeStatus_;
        pendingFadeStatus_.clear();
        UpdateTransportState();
    }
    ApplyAudioVolume();
    if (lyricsEditor_ != nullptr && lyricsWindow_ != nullptr) {
        // 淡出结束后的暂停/停止需要刷新编辑工具栏的播放按钮。
        InvalidateRect(lyricsWindow_, nullptr, FALSE);
    }
}

void MainWindow::ShowError(const std::wstring& message) {
    if (!closing_) {
        MessageBoxW(hwnd_, message.c_str(), AppTitle, MB_OK | MB_ICONERROR);
    }
}

} // namespace lockking
