#include "SettingsDialog.h"

#include <commdlg.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <string>
#include <vector>

#include "resource.h"
#include "CoreApi.h"
#include "Ui.h"

#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "msimg32.lib")
#pragma comment(lib, "comctl32.lib")

namespace lockking {

namespace {

constexpr int kPageAbout = 0;
constexpr int kPageFeatures = 1;
constexpr int kPageMedia = 2;
constexpr int kPageLyrics = 3;
constexpr int kPageShortcut = 4;
constexpr int kPageTool = 5;

constexpr COLORREF kSettingsChrome = RGB(7, 30, 52);
constexpr COLORREF kSettingsPanel = RGB(10, 36, 59);
constexpr COLORREF kSettingsAccent = RGB(102, 220, 255);
constexpr COLORREF kSettingsText = RGB(220, 239, 250);
constexpr COLORREF kSettingsMuted = RGB(157, 181, 199);
constexpr COLORREF kSettingsBorder = RGB(52, 88, 113);
constexpr COLORREF kSettingsSelected = RGB(30, 113, 178);

// 每个颜色按钮下方三个色块：分别显示起点、中间、终点颜色，点击直接选色。
struct LyricsColorEntry {
    int id;
    int category; // 0 面板、1 桌面、2 全屏
    int slot;     // 0 起点、1 中间、2 终点
};

const LyricsColorEntry kLyricsColorEntries[] = {
    { IDC_LRC_SWATCH_PANEL1, 0, 0 },
    { IDC_LRC_SWATCH_PANEL2, 0, 1 },
    { IDC_LRC_SWATCH_PANEL3, 0, 2 },
    { IDC_LRC_SWATCH_DESKTOP1, 1, 0 },
    { IDC_LRC_SWATCH_DESKTOP2, 1, 1 },
    { IDC_LRC_SWATCH_DESKTOP3, 1, 2 },
    { IDC_LRC_SWATCH_FULL1, 2, 0 },
    { IDC_LRC_SWATCH_FULL2, 2, 1 },
    { IDC_LRC_SWATCH_FULL3, 2, 2 },
};

const LyricsColorEntry* FindColorEntry(int id) {
    for (const LyricsColorEntry& entry : kLyricsColorEntries) {
        if (entry.id == id) {
            return &entry;
        }
    }
    return nullptr;
}

COLORREF ColorOfEntry(const AppSettings& s, const LyricsColorEntry& entry) {
    if (entry.category == 1) {
        return entry.slot == 0 ? s.desktopLyrics.color :
            entry.slot == 1 ? s.desktopLyrics.color2 : s.desktopLyrics.color3;
    }
    if (entry.category == 2) {
        return entry.slot == 0 ? s.fullscreenLyricsColor :
            entry.slot == 1 ? s.fullscreenLyricsColor2 : s.fullscreenLyricsColor3;
    }
    return entry.slot == 0 ? s.lyricsColor :
        entry.slot == 1 ? s.lyricsColor2 : s.lyricsColor3;
}

void SetColorOfEntry(AppSettings& s, const LyricsColorEntry& entry, COLORREF color) {
    if (entry.category == 1) {
        if (entry.slot == 0) {
            s.desktopLyrics.color = color;
        } else if (entry.slot == 1) {
            s.desktopLyrics.color2 = color;
        } else {
            s.desktopLyrics.color3 = color;
        }
        return;
    }
    if (entry.category == 2) {
        if (entry.slot == 0) {
            s.fullscreenLyricsColor = color;
        } else if (entry.slot == 1) {
            s.fullscreenLyricsColor2 = color;
        } else {
            s.fullscreenLyricsColor3 = color;
        }
        return;
    }
    if (entry.slot == 0) {
        s.lyricsColor = color;
    } else if (entry.slot == 1) {
        s.lyricsColor2 = color;
    } else {
        s.lyricsColor3 = color;
    }
}

void InvalidateColorSwatches(HWND dialog) {
    for (const LyricsColorEntry& entry : kLyricsColorEntries) {
        HWND swatch = GetDlgItem(dialog, entry.id);
        if (swatch != nullptr) {
            InvalidateRect(swatch, nullptr, TRUE);
        }
    }
}

const int kSettingsButtonIds[] = {
    IDC_ML_ADD, IDC_ML_REMOVE, IDC_ML_ADD_TO_PLAYLIST,
    IDC_LRC_COLOR, IDC_LRC_DESKTOP_COLOR, IDC_LRC_FULL_COLOR,
    IDC_LRC_SWATCH_PANEL1, IDC_LRC_SWATCH_PANEL2, IDC_LRC_SWATCH_PANEL3,
    IDC_LRC_SWATCH_DESKTOP1, IDC_LRC_SWATCH_DESKTOP2, IDC_LRC_SWATCH_DESKTOP3,
    IDC_LRC_SWATCH_FULL1, IDC_LRC_SWATCH_FULL2, IDC_LRC_SWATCH_FULL3,
    IDC_TOOL_CONVERT, IDC_TOOL_ASSOCIATE, IDC_SETTINGS_DEFAULTS, IDOK,
};

bool IsSettingsButton(int id) {
    for (int buttonId : kSettingsButtonIds) {
        if (buttonId == id) {
            return true;
        }
    }
    return false;
}

const int kSettingsCheckboxIds[] = {
    IDC_ML_AUTO_UPDATE, IDC_LRC_DESKTOP, IDC_LRC_LOCK, IDC_LRC_AUTOFIT, IDC_LRC_FULLSCREEN,
    IDC_LRC_SINGLE_LINE, IDC_LRC_KARAOKE,
    IDC_PLAY_FADE, IDC_PLAY_AUTOPLAY,
};

bool IsSettingsCheckbox(int id) {
    for (int checkboxId : kSettingsCheckboxIds) {
        if (checkboxId == id) {
            return true;
        }
    }
    return false;
}

const int kMediaPageIds[] = {
    IDC_ML_LABEL, IDC_ML_FOLDER_LIST, IDC_ML_ADD, IDC_ML_REMOVE,
    IDC_ML_COUNT, IDC_ML_AUTO_UPDATE, IDC_ML_ADD_TO_PLAYLIST, IDC_ML_HINT,
};
const int kLyricsPageIds[] = {
    IDC_LRC_DESKTOP, IDC_LRC_LOCK, IDC_LRC_FONT_LABEL,
    IDC_LRC_PANEL_FONTSIZE, IDC_LRC_PANEL_FONTSIZE_VAL,
    IDC_LRC_DESKTOP_FONT_LABEL, IDC_LRC_FONTSIZE, IDC_LRC_FONTSIZE_VAL,
    IDC_LRC_FULL_FONT_LABEL, IDC_LRC_FULL_FONTSIZE, IDC_LRC_FULL_FONTSIZE_VAL,
    IDC_LRC_COLOR, IDC_LRC_DESKTOP_COLOR, IDC_LRC_FULL_COLOR,
    IDC_LRC_SWATCH_PANEL1, IDC_LRC_SWATCH_PANEL2, IDC_LRC_SWATCH_PANEL3,
    IDC_LRC_SWATCH_DESKTOP1, IDC_LRC_SWATCH_DESKTOP2, IDC_LRC_SWATCH_DESKTOP3,
    IDC_LRC_SWATCH_FULL1, IDC_LRC_SWATCH_FULL2, IDC_LRC_SWATCH_FULL3,
    IDC_LRC_AUTOFIT, IDC_LRC_FULLSCREEN,
    IDC_LRC_SINGLE_LINE, IDC_LRC_KARAOKE,
    IDC_LRC_LINE_SPACING, IDC_LRC_LINE_SPACING_VAL, IDC_LRC_LINE_SPACING_LABEL,
    IDC_LRC_PADDING_X, IDC_LRC_PADDING_X_VAL, IDC_LRC_PADDING_X_LABEL,
};
const int kShortcutPageIds[] = { IDC_SHORTCUT_INFO };
const int kToolPageIds[] = { IDC_TOOL_CONVERT, IDC_TOOL_ASSOCIATE, IDC_PLAY_FADE,
    IDC_PLAY_FADE_DURATION_LABEL, IDC_PLAY_FADE_DURATION, IDC_PLAY_FADE_DURATION_VAL,
    IDC_PLAY_AUTOPLAY, IDC_TOOL_HINT };
const int kAboutPageIds[] = { IDC_ABOUT_ICON, IDC_ABOUT_TITLE, IDC_ABOUT_META1,
    IDC_ABOUT_META2, IDC_ABOUT_AUTHOR, IDC_ABOUT_META3, IDC_ABOUT_META4,
    IDC_ABOUT_SEPARATOR, IDC_ABOUT_BRIEF, IDC_ABOUT_INFO };
const int kFeaturesPageIds[] = { IDC_FEATURES_INFO };

struct PageGroup {
    const int* ids;
    int count;
};

const PageGroup kPages[] = {
    { kAboutPageIds, _countof(kAboutPageIds) },
    { kFeaturesPageIds, _countof(kFeaturesPageIds) },
    { kMediaPageIds, _countof(kMediaPageIds) },
    { kLyricsPageIds, _countof(kLyricsPageIds) },
    { kShortcutPageIds, _countof(kShortcutPageIds) },
    { kToolPageIds, _countof(kToolPageIds) },
};

const wchar_t* kPageTitles[] = {
    L"关于", L"功能介绍", L"媒体库设置", L"歌词设置", L"快捷键说明", L"工具",
};

SettingsHost* Host(HWND dialog) {
    return reinterpret_cast<SettingsHost*>(GetWindowLongPtrW(dialog, GWLP_USERDATA));
}

void ShowPage(HWND dialog, int page) {
    if (page < 0 || page >= _countof(kPages)) {
        page = 0;
    }
    for (int p = 0; p < _countof(kPages); ++p) {
        const int show = (p == page) ? SW_SHOW : SW_HIDE;
        for (int i = 0; i < kPages[p].count; ++i) {
            HWND control = GetDlgItem(dialog, kPages[p].ids[i]);
            if (control != nullptr) {
                ShowWindow(control, show);
            }
        }
    }
    SetDlgItemTextW(dialog, IDC_SETTINGS_HEADER, kPageTitles[page]);
    const HWND header = GetDlgItem(dialog, IDC_SETTINGS_HEADER);
    if (header != nullptr) {
        InvalidateRect(header, nullptr, TRUE);
    }
}

// 把对话框整体缩放到指定的像素尺寸（含标题栏），子控件按比例缩放并重新居中。
void FitDialogToPixels(HWND dialog, int targetWidth, int targetHeight) {
    RECT client{};
    RECT window{};
    if (dialog == nullptr || !GetClientRect(dialog, &client) || !GetWindowRect(dialog, &window)) {
        return;
    }
    const int curWidth = client.right - client.left;
    const int curHeight = client.bottom - client.top;
    const int frameWidth = (window.right - window.left) - curWidth;
    const int frameHeight = (window.bottom - window.top) - curHeight;
    const int targetClientWidth = targetWidth - frameWidth;
    const int targetClientHeight = targetHeight - frameHeight;
    if (curWidth <= 0 || curHeight <= 0 || targetClientWidth <= 0 || targetClientHeight <= 0) {
        return;
    }
    const double scaleX = static_cast<double>(targetClientWidth) / curWidth;
    const double scaleY = static_cast<double>(targetClientHeight) / curHeight;
    for (HWND child = GetWindow(dialog, GW_CHILD); child != nullptr;
        child = GetWindow(child, GW_HWNDNEXT)) {
        RECT rect{};
        if (!GetWindowRect(child, &rect)) {
            continue;
        }
        MapWindowPoints(HWND_DESKTOP, dialog, reinterpret_cast<POINT*>(&rect), 2);
        const int left = static_cast<int>(std::lround(rect.left * scaleX));
        const int top = static_cast<int>(std::lround(rect.top * scaleY));
        const int width = static_cast<int>(std::lround((rect.right - rect.left) * scaleX));
        const int height = static_cast<int>(std::lround((rect.bottom - rect.top) * scaleY));
        MoveWindow(child, left, top, (std::max)(1, width), (std::max)(1, height), FALSE);
    }
    HWND nav = GetDlgItem(dialog, IDC_SETTINGS_NAV);
    if (nav != nullptr) {
        HDC dc = GetDC(dialog);
        const int dpi = dc != nullptr ? GetDeviceCaps(dc, LOGPIXELSY) : 96;
        if (dc != nullptr) {
            ReleaseDC(dialog, dc);
        }
        const int itemHeight = static_cast<int>(std::lround(MulDiv(26, dpi, 96) * scaleY));
        SendMessageW(nav, LB_SETITEMHEIGHT, 0, (std::max)(1, itemHeight));
    }
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int x = work.left + ((work.right - work.left) - targetWidth) / 2;
    const int y = work.top + ((work.bottom - work.top) - targetHeight) / 2;
    SetWindowPos(dialog, nullptr, x, y, targetWidth, targetHeight,
        SWP_NOZORDER | SWP_NOACTIVATE);
}

std::wstring PickFolder(HWND owner, const wchar_t* title = L"选择媒体库目录") {
    std::wstring result;
    IFileOpenDialog* dialog = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&dialog));
    if (FAILED(hr) || dialog == nullptr) {
        return result;
    }
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dialog->SetTitle(title);
    if (SUCCEEDED(dialog->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && item != nullptr) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path != nullptr) {
                result = path;
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dialog->Release();
    return result;
}

bool PickColor(HWND owner, COLORREF& inOut) {
    static COLORREF customColors[16] = { 0 };
    CHOOSECOLORW cc{ sizeof(cc) };
    cc.hwndOwner = owner;
    cc.lpCustColors = customColors;
    cc.rgbResult = inOut;
    cc.Flags = CC_FULLOPEN | CC_RGBINIT;
    if (ChooseColorW(&cc)) {
        inOut = cc.rgbResult;
        return true;
    }
    return false;
}

// 三个字号滑杆共用：读取位置、写回设置、更新数值并应用；不是该滑杆时返回 false。
bool HandleLyricSizeScroll(HWND dialog, SettingsHost* host, WPARAM wParam, HWND source,
    int trackId, int valueId, int minSize, int maxSize, int* target, bool desktop) {
    HWND track = GetDlgItem(dialog, trackId);
    if (track == nullptr || source != track) {
        return false;
    }
    const int pos = std::clamp(static_cast<int>(SendMessageW(track, TBM_GETPOS, 0, 0)), minSize, maxSize);
    *target = pos;
    SetDlgItemTextW(dialog, valueId, (std::to_wstring(pos) + L" 号").c_str());
    if (desktop) {
        host->ApplyDesktopLyrics();
    } else {
        host->ApplyLyricsFonts();
    }
    if (LOWORD(wParam) != TB_THUMBTRACK) {
        host->SaveSettingsNow();
    }
    return true;
}

void RefreshMediaCount(HWND dialog) {
    SettingsHost* host = Host(dialog);
    if (host == nullptr) {
        return;
    }
    const std::wstring text = L"媒体库共 " + std::to_wstring(host->MediaLibraryTrackCount()) + L" 首";
    SetDlgItemTextW(dialog, IDC_ML_COUNT, text.c_str());
}

void InitMediaPage(HWND dialog) {
    SettingsHost* host = Host(dialog);
    if (host == nullptr) {
        return;
    }
    HWND list = GetDlgItem(dialog, IDC_ML_FOLDER_LIST);
    if (list != nullptr) {
        SendMessageW(list, LB_RESETCONTENT, 0, 0);
        for (const std::wstring& folder : host->Settings().mediaLibraryFolders) {
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(folder.c_str()));
        }
    }
    CheckDlgButton(dialog, IDC_ML_AUTO_UPDATE,
        host->Settings().mediaLibraryAutoUpdate ? BST_CHECKED : BST_UNCHECKED);
    RefreshMediaCount(dialog);
}

void InitLyricsPage(HWND dialog) {
    SettingsHost* host = Host(dialog);
    if (host == nullptr) {
        return;
    }
    const AppSettings& s = host->Settings();
    CheckDlgButton(dialog, IDC_LRC_DESKTOP, s.desktopLyrics.visible ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_LRC_LOCK, s.desktopLyrics.locked ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_LRC_AUTOFIT, s.lyricsAutoFit ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_LRC_FULLSCREEN, s.lyricsFullscreen ? BST_CHECKED : BST_UNCHECKED);
    HWND track = GetDlgItem(dialog, IDC_LRC_FONTSIZE);
    if (track != nullptr) {
        SendMessageW(track, TBM_SETRANGE, TRUE, MAKELPARAM(12, 48));
        SendMessageW(track, TBM_SETPOS, TRUE, s.desktopLyrics.fontSize);
    }
    SetDlgItemTextW(dialog, IDC_LRC_FONTSIZE_VAL,
        (std::to_wstring(s.desktopLyrics.fontSize) + L" 号").c_str());
    // 面板歌词与全屏歌词的字号独立调节。
    HWND panelTrack = GetDlgItem(dialog, IDC_LRC_PANEL_FONTSIZE);
    if (panelTrack != nullptr) {
        SendMessageW(panelTrack, TBM_SETRANGE, TRUE, MAKELPARAM(12, 28));
        SendMessageW(panelTrack, TBM_SETPOS, TRUE, s.panelLyricsFontSize);
    }
    SetDlgItemTextW(dialog, IDC_LRC_PANEL_FONTSIZE_VAL,
        (std::to_wstring(s.panelLyricsFontSize) + L" 号").c_str());
    HWND fullTrack = GetDlgItem(dialog, IDC_LRC_FULL_FONTSIZE);
    if (fullTrack != nullptr) {
        SendMessageW(fullTrack, TBM_SETRANGE, TRUE, MAKELPARAM(12, 48));
        SendMessageW(fullTrack, TBM_SETPOS, TRUE, s.fullscreenLyricsFontSize);
    }
    SetDlgItemTextW(dialog, IDC_LRC_FULL_FONTSIZE_VAL,
        (std::to_wstring(s.fullscreenLyricsFontSize) + L" 号").c_str());
    CheckDlgButton(dialog, IDC_LRC_SINGLE_LINE, s.lyricsSingleLine ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_LRC_KARAOKE, s.lyricsKaraoke ? BST_CHECKED : BST_UNCHECKED);
    HWND spacingTrack = GetDlgItem(dialog, IDC_LRC_LINE_SPACING);
    if (spacingTrack != nullptr) {
        SendMessageW(spacingTrack, TBM_SETRANGE, TRUE, MAKELPARAM(0, 16));
        SendMessageW(spacingTrack, TBM_SETPOS, TRUE, s.lyricsLineSpacing);
    }
    SetDlgItemTextW(dialog, IDC_LRC_LINE_SPACING_VAL,
        (std::to_wstring(s.lyricsLineSpacing) + L" 像素").c_str());
    HWND paddingTrack = GetDlgItem(dialog, IDC_LRC_PADDING_X);
    if (paddingTrack != nullptr) {
        SendMessageW(paddingTrack, TBM_SETRANGE, TRUE, MAKELPARAM(0, 300));
        SendMessageW(paddingTrack, TBM_SETTICFREQ, 50, 0);
        SendMessageW(paddingTrack, TBM_SETPOS, TRUE, s.lyricsPaddingX);
    }
    SetDlgItemTextW(dialog, IDC_LRC_PADDING_X_VAL,
        (std::to_wstring(s.lyricsPaddingX) + L" 像素").c_str());
}

// 全屏歌词与桌面歌词互斥：应用后同步两个复选框为真实状态。
void SyncLyricsChecks(HWND dialog, const AppSettings& s) {
    CheckDlgButton(dialog, IDC_LRC_DESKTOP, s.desktopLyrics.visible ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_LRC_FULLSCREEN, s.lyricsFullscreen ? BST_CHECKED : BST_UNCHECKED);
}

void InitToolPage(HWND dialog) {
    SettingsHost* host = Host(dialog);
    if (host == nullptr) {
        return;
    }
    const AppSettings& s = host->Settings();
    CheckDlgButton(dialog, IDC_PLAY_FADE, s.fadeEnabled ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_PLAY_AUTOPLAY, s.autoPlayOnStartup ? BST_CHECKED : BST_UNCHECKED);
    HWND track = GetDlgItem(dialog, IDC_PLAY_FADE_DURATION);
    if (track != nullptr) {
        SendMessageW(track, TBM_SETRANGE, TRUE, MAKELPARAM(0, 2000));
        SendMessageW(track, TBM_SETTICFREQ, 200, 0);
        SendMessageW(track, TBM_SETPOS, TRUE, s.fadeDurationMs);
    }
    SetDlgItemTextW(dialog, IDC_PLAY_FADE_DURATION_VAL,
        (std::to_wstring(s.fadeDurationMs) + L" 毫秒").c_str());
}

// 拖动窗口时吸附对齐到播放器的主窗口与各面板窗口边缘。

void InitShortcutPage(HWND dialog) {
    const std::wstring text =
        L"全局快捷键（F1~F12）\r\n\r\n"
        L"F1    播放 / 暂停\r\n"
        L"F2    上一首\r\n"
        L"F3    下一首\r\n"
        L"F4    音量 -\r\n"
        L"F5    音量 +\r\n"
        L"F6    静音 / 取消静音\r\n"
        L"F7    显示 / 隐藏均衡器\r\n"
        L"F8    添加音乐文件\r\n"
        L"F9    添加文件夹\r\n"
        L"F10   桌面歌词\r\n"
        L"F11   全屏歌词\r\n"
        L"F12   设置\r\n\r\n"
        L"列表快捷键\r\n\r\n"
        L"Ctrl+A   全选播放列表\r\n\r\n"
        L"提示：F1~F12 在播放器窗口和设置窗口内均可使用，全选在播放列表内使用。";
    SetDlgItemTextW(dialog, IDC_SHORTCUT_INFO, text.c_str());
}

void InitAboutPage(HWND dialog) {
    SetDlgItemTextW(dialog, IDC_ABOUT_TITLE, L"开锁哥17787860873");
    SetDlgItemTextW(dialog, IDC_ABOUT_META1, L"作者：");
    SetDlgItemTextW(dialog, IDC_ABOUT_AUTHOR, L"周师");
    SetDlgItemTextW(dialog, IDC_ABOUT_META2, L"版权所有：周师开锁服务部");
    SetDlgItemTextW(dialog, IDC_ABOUT_META3, L"版本：1.0.2.0");
    SetDlgItemTextW(dialog, IDC_ABOUT_META4, L"日期：2026-12-05");
    const std::wstring intro =
        L"开锁哥17787860873 是一款轻巧的 Windows 音乐播放器，\r\n"
        L"无需联网即可播放本地音频，界面简洁、操作流畅。\r\n"
        L"\r\n"
        L"支持 MP3 / WAV / FLAC / WMA / M4A / AAC 等格式，\r\n"
        L"可自动匹配同步歌词，并提供桌面与全屏歌词。\r\n"
        L"\r\n"
        L"内置 10 段均衡器与三种频谱视觉，支持顺序、\r\n"
        L"单曲循环、列表循环、随机等播放模式。\r\n"
        L"还可切换迷你模式与托盘运行，\r\n"
        L"设置和播放列表均保存在本地，随开随用。";
    SetDlgItemTextW(dialog, IDC_ABOUT_INFO, intro.c_str());
    InvalidateRect(GetDlgItem(dialog, IDC_ABOUT_INFO), nullptr, TRUE);
}

void InitFeaturesPage(HWND dialog) {
    const std::wstring features =
        L"· 音频格式：MP3 / WAV / FLAC / WMA / M4A / AAC\r\n"
        L"· 播放列表：多列表管理、快速搜索定位，支持拖放添加\r\n"
        L"· 歌词：自动匹配同步歌词，面板 / 桌面 / 全屏三种显示\r\n"
        L"· 歌词样式：三种歌词字号、颜色各自独立，可选三色渐变\r\n"
        L"· 歌词排版：当前行放大高亮，上下行按比例缩小，行距随字号自适应\r\n"
        L"· 进度条：彩虹流光色带，播放时持续向前流动\r\n"
        L"· 音效：三种频谱视觉（点击切换）+ 10 段均衡器\r\n"
        L"· 播放：顺序 / 单曲循环 / 列表循环 / 随机\r\n"
        L"· 工具：音频格式转换、迷你模式、托盘、媒体库更新、文件关联\r\n"
        L"· 界面：简洁深色风格，快捷键 F1–F12，设置修改后立即保存\r\n"
        L"· 数据：设置与播放列表保存在本地\r\n"
        L"运行环境：Windows 7 SP1 / 8 / 8.1 / 10 / 11";
    SetDlgItemTextW(dialog, IDC_FEATURES_INFO, features.c_str());
    InvalidateRect(GetDlgItem(dialog, IDC_FEATURES_INFO), nullptr, TRUE);
}

constexpr wchar_t HandCursorPreviousProcProperty[] = L"LockKingSettingsHandCursorPrev";
constexpr wchar_t LinkTooltipProperty[] = L"LockKingSettingsLinkTooltip";
constexpr wchar_t HeaderFontProperty[] = L"LockKingSettingsHeaderFont";
constexpr wchar_t TitleFontProperty[] = L"LockKingSettingsTitleFont";
constexpr wchar_t BriefFontProperty[] = L"LockKingSettingsBriefFont";

HFONT CreateUiFont(int pointSize, int weight) {
    HDC screenDc = GetDC(nullptr);
    const int dpi = screenDc != nullptr ? GetDeviceCaps(screenDc, LOGPIXELSY) : 96;
    if (screenDc != nullptr) {
        ReleaseDC(nullptr, screenDc);
    }
    return CreateFontW(-MulDiv(pointSize, dpi, 72), 0, 0, 0, weight, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH, L"Microsoft YaHei UI");
}

LRESULT CALLBACK HandCursorProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_SETCURSOR) {
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return TRUE;
    }
    const auto previous = reinterpret_cast<WNDPROC>(GetPropW(hwnd, HandCursorPreviousProcProperty));
    return CallWindowProcW(previous, hwnd, message, wParam, lParam);
}

void SubclassHandCursor(HWND control) {
    if (control == nullptr || GetPropW(control, HandCursorPreviousProcProperty) != nullptr) {
        return;
    }
    const LONG_PTR previous = GetWindowLongPtrW(control, GWLP_WNDPROC);
    SetPropW(control, HandCursorPreviousProcProperty, reinterpret_cast<HANDLE>(previous));
    SetWindowLongPtrW(control, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&HandCursorProc));
}

constexpr wchar_t NavHoverProperty[] = L"LockKingSettingsNavHover";
constexpr wchar_t NavPreviousProcProperty[] = L"LockKingSettingsNavPrevProc";

// 导航列表的悬停跟踪：记录鼠标所在项并触发重绘。
LRESULT CALLBACK NavHoverProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_MOUSEMOVE) {
        const POINT point{ static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)) };
        const LRESULT hit = SendMessageW(hwnd, LB_ITEMFROMPOINT, 0, POINTTOPOINTS(point));
        const int index = HIWORD(hit) != 0 ? -1 : static_cast<int>(LOWORD(hit));
        const int previous = static_cast<int>(reinterpret_cast<INT_PTR>(
            GetPropW(hwnd, NavHoverProperty))) - 1;
        if (index != previous) {
            RECT rect{};
            if (previous >= 0 && SendMessageW(hwnd, LB_GETITEMRECT, previous,
                    reinterpret_cast<LPARAM>(&rect)) != LB_ERR) {
                InvalidateRect(hwnd, &rect, FALSE);
            }
            SetPropW(hwnd, NavHoverProperty,
                reinterpret_cast<HANDLE>(static_cast<INT_PTR>(index + 1)));
            if (index >= 0 && SendMessageW(hwnd, LB_GETITEMRECT, index,
                    reinterpret_cast<LPARAM>(&rect)) != LB_ERR) {
                InvalidateRect(hwnd, &rect, FALSE);
            }
        }
        TRACKMOUSEEVENT track{ sizeof(track), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&track);
    } else if (message == WM_MOUSELEAVE) {
        const int previous = static_cast<int>(reinterpret_cast<INT_PTR>(
            GetPropW(hwnd, NavHoverProperty))) - 1;
        if (previous >= 0) {
            RECT rect{};
            if (SendMessageW(hwnd, LB_GETITEMRECT, previous,
                    reinterpret_cast<LPARAM>(&rect)) != LB_ERR) {
                InvalidateRect(hwnd, &rect, FALSE);
            }
        }
        RemovePropW(hwnd, NavHoverProperty);
    }
    const auto previousProc = reinterpret_cast<WNDPROC>(
        GetPropW(hwnd, NavPreviousProcProperty));
    return CallWindowProcW(previousProc, hwnd, message, wParam, lParam);
}

void SubclassNavHover(HWND nav) {
    if (nav == nullptr || GetPropW(nav, NavPreviousProcProperty) != nullptr) {
        return;
    }
    const LONG_PTR previous = GetWindowLongPtrW(nav, GWLP_WNDPROC);
    SetPropW(nav, NavPreviousProcProperty, reinterpret_cast<HANDLE>(previous));
    SetWindowLongPtrW(nav, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&NavHoverProc));
}

void FillSolid(HDC dc, const RECT& rect, COLORREF color) {
    const HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
}

void ApplyDarkTitleBar(HWND dialog) {
    using SetAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    const HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (dwm == nullptr) {
        return;
    }
    const auto setAttribute = reinterpret_cast<SetAttribute>(
        reinterpret_cast<void*>(GetProcAddress(dwm, "DwmSetWindowAttribute")));
    if (setAttribute != nullptr) {
        const BOOL enabled = TRUE;
        if (FAILED(setAttribute(dialog, 20, &enabled, sizeof(enabled)))) {
            setAttribute(dialog, 19, &enabled, sizeof(enabled));
        }
    }
    FreeLibrary(dwm);
}

// 左侧导航强调条：两端渐隐的细横线。
void DrawFadedSeparator(HDC dc, const RECT& rect) {
    const int width = rect.right - rect.left;
    if (width <= 0) {
        return;
    }
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = 1;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC memoryDc = CreateCompatibleDC(dc);
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (memoryDc == nullptr || bitmap == nullptr || bits == nullptr) {
        if (bitmap != nullptr) {
            DeleteObject(bitmap);
        }
        if (memoryDc != nullptr) {
            DeleteDC(memoryDc);
        }
        return;
    }
    auto* pixels = static_cast<DWORD*>(bits);
    const int ramp = width / 4 > 1 ? width / 4 : 1;
    for (int x = 0; x < width; ++x) {
        int alpha = 255;
        if (x < ramp) {
            alpha = x * 255 / ramp;
        } else if (x >= width - ramp) {
            alpha = (width - 1 - x) * 255 / ramp;
        }
        pixels[x] = (static_cast<DWORD>(alpha) << 24) | kSettingsBorder;
    }
    const HGDIOBJ oldBitmap = SelectObject(memoryDc, bitmap);
    BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    AlphaBlend(dc, rect.left, rect.bottom - 1, width, 1, memoryDc, 0, 0, width, 1, blend);
    SelectObject(memoryDc, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(memoryDc);
}

// 左侧导航沿用主窗口深蓝背景，选中项使用蓝色渐变。
void DrawNavItem(const DRAWITEMSTRUCT& item) {
    RECT rect = item.rcItem;
    if (item.itemID == static_cast<UINT>(-1)) {
        FillSolid(item.hDC, rect, kSettingsChrome);
        return;
    }
    const bool selected = (item.itemState & ODS_SELECTED) != 0;
    const int hovered = static_cast<int>(reinterpret_cast<INT_PTR>(
        GetPropW(item.hwndItem, L"LockKingSettingsNavHover"))) - 1;
    if (selected) {
        ui::FillGradient(item.hDC, rect, kSettingsSelected, RGB(26, 95, 208), false);
        SetTextColor(item.hDC, RGB(255, 255, 255));
    } else {
        FillSolid(item.hDC, rect, kSettingsChrome);
        SetTextColor(item.hDC,
            static_cast<int>(item.itemID) == hovered ? kSettingsAccent : kSettingsText);
    }
    wchar_t text[128]{};
    SendMessageW(item.hwndItem, LB_GETTEXT, item.itemID, reinterpret_cast<LPARAM>(text));
    SetBkMode(item.hDC, TRANSPARENT);
    RECT textRect = rect;
    DrawTextW(item.hDC, text, -1, &textRect, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    if (selected) {
        // 箭头标记单独绘制，文字保持水平居中。
        RECT markerRect = rect;
        markerRect.left += 4;
        DrawTextW(item.hDC, L"▸", -1, &markerRect, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    }
    if (!selected) {
        RECT lineRect = rect;
        lineRect.left += 12;
        // 所有导航项使用同一长度的分隔线，向右延伸至靠近分区线的位置。
        lineRect.right = rect.right - 12;
        SIZE textSize{};
        if (GetTextExtentPoint32W(item.hDC, L"快捷键", 3, &textSize)) {
            const int minRight = lineRect.left + textSize.cx + 10;
            if (lineRect.right < minRight) {
                lineRect.right = minRight;
            }
        }
        if (lineRect.right > rect.right - 8) {
            lineRect.right = rect.right - 8;
        }
        DrawFadedSeparator(item.hDC, lineRect);
    }
}

// 页面标题使用面板蓝背景、浅色文字和蓝灰分隔线。
void DrawHeader(const DRAWITEMSTRUCT& item) {
    RECT rect = item.rcItem;
    FillSolid(item.hDC, rect, kSettingsPanel);
    wchar_t text[128]{};
    GetWindowTextW(item.hwndItem, text, _countof(text));
    HFONT font = reinterpret_cast<HFONT>(GetPropW(GetParent(item.hwndItem), HeaderFontProperty));
    HGDIOBJ oldFont = font != nullptr ? SelectObject(item.hDC, font) : nullptr;
    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, kSettingsText);
    RECT textRect = rect;
    textRect.left += 2;
    textRect.bottom -= 2;
    DrawTextW(item.hDC, text, -1, &textRect, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    if (oldFont != nullptr) {
        SelectObject(item.hDC, oldFont);
    }
    RECT line{ rect.left, rect.bottom - 1, rect.right, rect.bottom };
    HBRUSH lineBrush = CreateSolidBrush(kSettingsBorder);
    if (lineBrush != nullptr) {
        FillRect(item.hDC, &line, lineBrush);
        DeleteObject(lineBrush);
    }
}

// 计算静态文本控件中文字实际占用的矩形（对话框客户区坐标）。
bool GetControlTextRect(HWND dialog, HWND control, RECT& textRect) {
    if (control == nullptr) {
        return false;
    }
    RECT rect{};
    if (!GetWindowRect(control, &rect)) {
        return false;
    }
    wchar_t text[512]{};
    const int length = GetWindowTextW(control, text, _countof(text));
    if (length <= 0) {
        return false;
    }
    HDC dc = GetDC(control);
    const HFONT font = reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0));
    const HGDIOBJ oldFont = font != nullptr ? SelectObject(dc, font) : nullptr;
    SIZE extent{};
    GetTextExtentPoint32W(dc, text, length, &extent);
    if (oldFont != nullptr) {
        SelectObject(dc, oldFont);
    }
    ReleaseDC(control, dc);

    POINT topLeft{ rect.left, rect.top };
    ScreenToClient(dialog, &topLeft);
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(control, GWL_STYLE));
    int left = topLeft.x;
    if ((style & SS_CENTER) != 0) {
        left += (width - extent.cx) / 2;
    } else if ((style & SS_RIGHT) != 0) {
        left += width - extent.cx;
    }
    const int top = topLeft.y + (height - extent.cy) / 2;
    textRect = RECT{ left - 2, top - 2, left + extent.cx + 2, top + extent.cy + 2 };
    return true;
}

// 超链接热区只覆盖文字本身，避免控件右侧的空白也被当成链接。
bool IsPointInControlText(HWND dialog, int controlId, POINT clientPoint) {
    RECT textRect{};
    return GetControlTextRect(dialog, GetDlgItem(dialog, controlId), textRect) &&
        PtInRect(&textRect, clientPoint) != FALSE;
}


bool IsContentControl(HWND dialog, HWND control) {
    if (control == nullptr) {
        return false;
    }
    const HWND content = GetDlgItem(dialog, IDC_SETTINGS_CONTENT);
    RECT controlRect{};
    RECT contentRect{};
    if (content == nullptr || !GetWindowRect(control, &controlRect) ||
        !GetWindowRect(content, &contentRect)) {
        return false;
    }
    return controlRect.left >= contentRect.left &&
        controlRect.top >= contentRect.top &&
        controlRect.bottom <= contentRect.bottom;
}

constexpr wchar_t SettingsButtonPreviousProperty[] = L"LockKingSettingsButtonPrevious";
constexpr wchar_t SettingsButtonHoverProperty[] = L"LockKingSettingsButtonHover";
constexpr wchar_t SettingsCheckboxMarkerProperty[] = L"LockKingSettingsCheckbox";
constexpr wchar_t SettingsCheckboxCheckedProperty[] = L"LockKingSettingsCheckboxChecked";

LRESULT CALLBACK SettingsButtonProc(HWND button, UINT message, WPARAM wParam, LPARAM lParam) {
    const auto previous = reinterpret_cast<WNDPROC>(GetPropW(button, SettingsButtonPreviousProperty));
    if (GetPropW(button, SettingsCheckboxMarkerProperty) != nullptr) {
        if (message == BM_GETCHECK) {
            return GetPropW(button, SettingsCheckboxCheckedProperty) != nullptr ? BST_CHECKED : BST_UNCHECKED;
        }
        if (message == BM_SETCHECK) {
            if (wParam == BST_CHECKED) {
                SetPropW(button, SettingsCheckboxCheckedProperty, reinterpret_cast<HANDLE>(static_cast<INT_PTR>(1)));
            } else {
                RemovePropW(button, SettingsCheckboxCheckedProperty);
            }
            InvalidateRect(button, nullptr, FALSE);
            return 0;
        }
    }
    if (message == WM_MOUSEMOVE) {
        if (GetPropW(button, SettingsButtonHoverProperty) == nullptr) {
            SetPropW(button, SettingsButtonHoverProperty, reinterpret_cast<HANDLE>(static_cast<INT_PTR>(1)));
            InvalidateRect(button, nullptr, FALSE);
        }
        TRACKMOUSEEVENT tracking{ sizeof(tracking), TME_LEAVE, button, 0 };
        TrackMouseEvent(&tracking);
    } else if (message == WM_MOUSELEAVE || message == WM_CAPTURECHANGED) {
        RemovePropW(button, SettingsButtonHoverProperty);
        InvalidateRect(button, nullptr, FALSE);
    } else if (message == WM_SETCURSOR && IsWindowEnabled(button)) {
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return TRUE;
    }
    if (message == WM_NCDESTROY) {
        RemovePropW(button, SettingsButtonHoverProperty);
        RemovePropW(button, SettingsCheckboxCheckedProperty);
        RemovePropW(button, SettingsCheckboxMarkerProperty);
        RemovePropW(button, SettingsButtonPreviousProperty);
        if (previous != nullptr) {
            SetWindowLongPtrW(button, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(previous));
        }
    }
    return previous != nullptr ? CallWindowProcW(previous, button, message, wParam, lParam)
        : DefWindowProcW(button, message, wParam, lParam);
}

void SubclassSettingsButton(HWND button) {
    if (button == nullptr || GetPropW(button, SettingsButtonPreviousProperty) != nullptr) {
        return;
    }
    const LONG_PTR previous = GetWindowLongPtrW(button, GWLP_WNDPROC);
    SetPropW(button, SettingsButtonPreviousProperty, reinterpret_cast<HANDLE>(previous));
    SetWindowLongPtrW(button, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&SettingsButtonProc));
}

void SubclassSettingsCheckbox(HWND checkbox) {
    if (checkbox == nullptr) {
        return;
    }
    SetPropW(checkbox, SettingsCheckboxMarkerProperty, reinterpret_cast<HANDLE>(static_cast<INT_PTR>(1)));
    SubclassSettingsButton(checkbox);
}

void DrawSettingsButton(HWND dialog, const DRAWITEMSTRUCT& item) {
    const bool primary = item.CtlID == IDOK;
    const bool hovered = GetPropW(item.hwndItem, SettingsButtonHoverProperty) != nullptr;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const bool focused = (item.itemState & ODS_FOCUS) != 0;
    const COLORREF area = IsContentControl(dialog, item.hwndItem) ? kSettingsPanel : kSettingsChrome;
    FillSolid(item.hDC, item.rcItem, area);

    // 颜色色块：显示该歌词起点 / 中间 / 终点的当前颜色。
    const LyricsColorEntry* colorEntry = FindColorEntry(static_cast<int>(item.CtlID));
    if (colorEntry != nullptr) {
        COLORREF color = kSettingsAccent;
        SettingsHost* host = Host(dialog);
        if (host != nullptr) {
            color = ColorOfEntry(host->Settings(), *colorEntry);
        }
        RECT swatch = item.rcItem;
        InflateRect(&swatch, -1, -1);
        const HBRUSH swatchBrush = CreateSolidBrush(color);
        FillRect(item.hDC, &swatch, swatchBrush);
        DeleteObject(swatchBrush);
        const HPEN swatchPen = CreatePen(PS_SOLID, 1,
            hovered ? kSettingsAccent : kSettingsBorder);
        const HGDIOBJ oldSwatchPen = SelectObject(item.hDC, swatchPen);
        const HGDIOBJ oldSwatchBrush = SelectObject(item.hDC, GetStockObject(NULL_BRUSH));
        Rectangle(item.hDC, swatch.left, swatch.top, swatch.right, swatch.bottom);
        SelectObject(item.hDC, oldSwatchBrush);
        SelectObject(item.hDC, oldSwatchPen);
        DeleteObject(swatchPen);
        return;
    }

    COLORREF fill = primary ? RGB(26, 95, 208) : kSettingsPanel;
    if (disabled) {
        fill = RGB(18, 43, 60);
    } else if (pressed) {
        fill = primary ? RGB(19, 72, 159) : RGB(7, 30, 52);
    } else if (hovered) {
        fill = primary ? RGB(43, 119, 231) : RGB(20, 57, 82);
    }
    const HBRUSH brush = CreateSolidBrush(fill);
    const HPEN pen = CreatePen(PS_SOLID, 1,
        primary || hovered ? kSettingsAccent : kSettingsBorder);
    const HGDIOBJ oldBrush = SelectObject(item.hDC, brush);
    const HGDIOBJ oldPen = SelectObject(item.hDC, pen);
    RoundRect(item.hDC, item.rcItem.left, item.rcItem.top, item.rcItem.right, item.rcItem.bottom, 12, 12);
    SelectObject(item.hDC, oldPen);
    SelectObject(item.hDC, oldBrush);
    DeleteObject(pen);
    DeleteObject(brush);

    wchar_t text[256]{};
    GetWindowTextW(item.hwndItem, text, _countof(text));
    const HFONT font = reinterpret_cast<HFONT>(SendMessageW(item.hwndItem, WM_GETFONT, 0, 0));
    ui::DrawText(item.hDC, text, font, item.rcItem,
        disabled ? kSettingsMuted : (primary ? RGB(255, 255, 255) : kSettingsAccent),
        DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    if (focused) {
        RECT focus = item.rcItem;
        InflateRect(&focus, -3, -3);
        const HPEN focusPen = CreatePen(PS_SOLID, 1, RGB(176, 226, 255));
        const HGDIOBJ oldFocusPen = SelectObject(item.hDC, focusPen);
        const HGDIOBJ oldFocusBrush = SelectObject(item.hDC, GetStockObject(NULL_BRUSH));
        RoundRect(item.hDC, focus.left, focus.top, focus.right, focus.bottom, 8, 8);
        SelectObject(item.hDC, oldFocusBrush);
        SelectObject(item.hDC, oldFocusPen);
        DeleteObject(focusPen);
    }
}

void DrawSettingsCheckbox(HWND dialog, const DRAWITEMSTRUCT& item) {
    const bool checked = SendMessageW(item.hwndItem, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const bool hovered = GetPropW(item.hwndItem, SettingsButtonHoverProperty) != nullptr;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const COLORREF area = IsContentControl(dialog, item.hwndItem) ? kSettingsPanel : kSettingsChrome;
    FillSolid(item.hDC, item.rcItem, area);

    RECT box{ item.rcItem.left, item.rcItem.top, item.rcItem.left + 14, item.rcItem.top + 14 };
    box.top = item.rcItem.top + ((item.rcItem.bottom - item.rcItem.top) - 14) / 2;
    box.bottom = box.top + 14;
    const HBRUSH boxBrush = CreateSolidBrush(checked ? kSettingsSelected :
        (pressed ? kSettingsChrome : kSettingsPanel));
    const HPEN boxPen = CreatePen(PS_SOLID, 1,
        disabled ? kSettingsMuted : (hovered || checked ? kSettingsAccent : kSettingsBorder));
    const HGDIOBJ oldBrush = SelectObject(item.hDC, boxBrush);
    const HGDIOBJ oldPen = SelectObject(item.hDC, boxPen);
    RoundRect(item.hDC, box.left, box.top, box.right, box.bottom, 4, 4);
    SelectObject(item.hDC, oldBrush);
    SelectObject(item.hDC, oldPen);
    DeleteObject(boxBrush);
    DeleteObject(boxPen);
    if (checked) {
        const HPEN checkPen = CreatePen(PS_SOLID, 2, RGB(245, 253, 255));
        const HGDIOBJ oldCheckPen = SelectObject(item.hDC, checkPen);
        MoveToEx(item.hDC, box.left + 3, box.top + 7, nullptr);
        LineTo(item.hDC, box.left + 6, box.top + 10);
        LineTo(item.hDC, box.left + 11, box.top + 4);
        SelectObject(item.hDC, oldCheckPen);
        DeleteObject(checkPen);
    }

    wchar_t text[512]{};
    GetWindowTextW(item.hwndItem, text, _countof(text));
    RECT label{ box.right + 7, item.rcItem.top, item.rcItem.right, item.rcItem.bottom };
    const HFONT font = reinterpret_cast<HFONT>(SendMessageW(item.hwndItem, WM_GETFONT, 0, 0));
    ui::DrawText(item.hDC, text, font, label, disabled ? kSettingsMuted : kSettingsText,
        DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
}

INT_PTR CALLBACK SettingsDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(dialog, GWLP_USERDATA, static_cast<LONG_PTR>(lParam));
        const HICON icon = LoadIconW(AppInstance(), MAKEINTRESOURCEW(IDI_APP_ICON));
        SendMessageW(dialog, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
        SendMessageW(dialog, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
        SubclassHandCursor(GetDlgItem(dialog, IDC_ABOUT_EMAIL_LINK));
        SubclassHandCursor(GetDlgItem(dialog, IDC_ABOUT_WEBSITE_LINK));
        SubclassHandCursor(GetDlgItem(dialog, IDC_SETTINGS_WEBSITE_LINK));
        SubclassHandCursor(GetDlgItem(dialog, IDC_SETTINGS_EMAIL_LINK));
        SubclassHandCursor(GetDlgItem(dialog, IDC_ABOUT_AUTHOR));
        if (SettingsHost* host = Host(dialog)) {
            host->SetSettingsDialog(dialog);
        }
        SetWindowTextW(dialog, L"开锁哥17787860873 - 选项");
        ApplyDarkTitleBar(dialog);
        for (int buttonId : kSettingsButtonIds) {
            SubclassSettingsButton(GetDlgItem(dialog, buttonId));
        }
        for (int checkboxId : kSettingsCheckboxIds) {
            SubclassSettingsCheckbox(GetDlgItem(dialog, checkboxId));
        }
        HWND nav = GetDlgItem(dialog, IDC_SETTINGS_NAV);
        if (nav != nullptr) {
            SendMessageW(nav, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"关于"));
            SendMessageW(nav, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"功能介绍"));
            SendMessageW(nav, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"媒体库"));
            SendMessageW(nav, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"歌词"));
            SendMessageW(nav, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"快捷键"));
            SendMessageW(nav, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"工具"));
            SendMessageW(nav, LB_SETCURSEL, kPageAbout, 0);
            SubclassNavHover(nav);
            HDC screenDc = GetDC(dialog);
            const int dpi = screenDc != nullptr ? GetDeviceCaps(screenDc, LOGPIXELSY) : 96;
            if (screenDc != nullptr) {
                ReleaseDC(dialog, screenDc);
            }
            SendMessageW(nav, LB_SETITEMHEIGHT, 0, MulDiv(26, dpi, 96));
        }
        PostMessageW(dialog, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(GetDlgItem(dialog, IDC_SETTINGS_NAV)), TRUE);
        HFONT headerFont = CreateUiFont(11, FW_BOLD);
        HFONT titleFont = CreateUiFont(16, FW_BOLD);
        HFONT briefFont = CreateUiFont(10, FW_BOLD);
        SetPropW(dialog, HeaderFontProperty, headerFont);
        SetPropW(dialog, TitleFontProperty, titleFont);
        SetPropW(dialog, BriefFontProperty, briefFont);
        SendMessageW(GetDlgItem(dialog, IDC_ABOUT_TITLE), WM_SETFONT,
            reinterpret_cast<WPARAM>(titleFont), TRUE);
        SendMessageW(GetDlgItem(dialog, IDC_ABOUT_BRIEF), WM_SETFONT,
            reinterpret_cast<WPARAM>(briefFont), TRUE);
        InitMediaPage(dialog);
        InitLyricsPage(dialog);
        InitToolPage(dialog);
        InitShortcutPage(dialog);
        InitAboutPage(dialog);
        InitFeaturesPage(dialog);
        ShowPage(dialog, kPageAbout);
        // 页面文字就绪后再注册链接提示：热区按文字宽度计算，并与关于页联动。
        HWND linkTip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
            WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
            CW_USEDEFAULT, CW_USEDEFAULT, dialog, nullptr, AppInstance(), nullptr);
        if (linkTip != nullptr) {
            struct LinkTipEntry {
                int id;
                const wchar_t* text;
            };
            const LinkTipEntry entries[] = {
                { IDC_SETTINGS_WEBSITE_LINK, L"https://www.zsfks.top/player.php" },
                { IDC_SETTINGS_EMAIL_LINK, L"zsfks@qq.com" },
                { IDC_ABOUT_AUTHOR, L"zsfks@qq.com" },
            };
            for (const LinkTipEntry& entry : entries) {
                HWND control = GetDlgItem(dialog, entry.id);
                if (control == nullptr) {
                    continue;
                }
                // 链接是带 SS_NOTIFY 的静态文本，直接以控件为提示工具。
                TOOLINFOW tool{ sizeof(tool) };
                tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
                tool.hwnd = dialog;
                tool.uId = reinterpret_cast<UINT_PTR>(control);
                tool.lpszText = const_cast<LPWSTR>(entry.text);
                SendMessageW(linkTip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
            }
            SendMessageW(linkTip, TTM_SETMAXTIPWIDTH, 0, 400);
            SetPropW(dialog, LinkTooltipProperty, linkTip);
        }
        FitDialogToPixels(dialog, 660, 528);
        return TRUE;
    }
    case WM_MEASUREITEM: {
        auto* measure = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
        if (measure != nullptr && measure->CtlID == IDC_SETTINGS_NAV) {
            HDC screenDc = GetDC(dialog);
            const int dpi = screenDc != nullptr ? GetDeviceCaps(screenDc, LOGPIXELSY) : 96;
            if (screenDc != nullptr) {
                ReleaseDC(dialog, screenDc);
            }
            measure->itemHeight = static_cast<UINT>(MulDiv(26, dpi, 96));
            return TRUE;
        }
        break;
    }
    case WM_DRAWITEM: {
        auto* item = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
        if (item != nullptr && item->CtlID == IDC_SETTINGS_NAV) {
            DrawNavItem(*item);
            return TRUE;
        }
        if (item != nullptr && item->CtlID == IDC_SETTINGS_CONTENT) {
            FillSolid(item->hDC, item->rcItem, kSettingsPanel);
            return TRUE;
        }
        if (item != nullptr && item->CtlID == IDC_SETTINGS_HEADER) {
            DrawHeader(*item);
            return TRUE;
        }
        if (item != nullptr && item->CtlID == IDC_SETTINGS_DIVIDER) {
            // 导航与内容区之间的分区线。
            FillSolid(item->hDC, item->rcItem, kSettingsChrome);
            RECT line = item->rcItem;
            line.left += 1;
            line.right = line.left + 2;
            FillSolid(item->hDC, line, kSettingsBorder);
            return TRUE;
        }
        if (item != nullptr &&
            (item->CtlID == IDC_ABOUT_INFO || item->CtlID == IDC_FEATURES_INFO)) {
            // 简介/功能介绍自绘：按行数均分高度，让多行文字之间留出清晰间距。
            FillSolid(item->hDC, item->rcItem, kSettingsPanel);
            wchar_t text[4096]{};
            GetWindowTextW(item->hwndItem, text, _countof(text));
            int lineCount = 1;
            for (const wchar_t* p = text; *p != L'\0'; ++p) {
                if (*p == L'\n') {
                    ++lineCount;
                }
            }
            const int controlHeight = item->rcItem.bottom - item->rcItem.top;
            int pitch = lineCount > 0 ? controlHeight / lineCount : controlHeight;
            if (pitch < 1) {
                pitch = 1;
            }
            HFONT bodyFont = reinterpret_cast<HFONT>(SendMessageW(item->hwndItem, WM_GETFONT, 0, 0));
            if (bodyFont == nullptr) {
                bodyFont = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
            }
            const HFONT headerFont = reinterpret_cast<HFONT>(GetPropW(dialog, BriefFontProperty));
            const HGDIOBJ oldFont = SelectObject(item->hDC, bodyFont);
            SetBkMode(item->hDC, TRANSPARENT);
            SetTextColor(item->hDC, kSettingsText);
            int y = item->rcItem.top;
            const wchar_t* lineStart = text;
            for (int i = 0; i < lineCount; ++i) {
                const wchar_t* lineEnd = lineStart;
                while (*lineEnd != L'\0' && *lineEnd != L'\n' && *lineEnd != L'\r') {
                    ++lineEnd;
                }
                const int length = static_cast<int>(lineEnd - lineStart);
                if (length > 0) {
                    const bool isHeader = length == 4 && wcsncmp(lineStart, L"主要功能", 4) == 0;
                    if (isHeader) {
                        SetTextColor(item->hDC, kSettingsAccent);
                        if (headerFont != nullptr) {
                            SelectObject(item->hDC, headerFont);
                        }
                    }
                    TextOutW(item->hDC, item->rcItem.left, y, lineStart, length);
                    if (isHeader) {
                        SetTextColor(item->hDC, kSettingsText);
                        if (headerFont != nullptr) {
                            SelectObject(item->hDC, bodyFont);
                        }
                    }
                }
                y += pitch;
                if (*lineEnd == L'\0') {
                    break;
                }
                lineStart = lineEnd + 1;
                if (*lineStart == L'\n') {
                    ++lineStart;
                }
            }
            if (oldFont != nullptr) {
                SelectObject(item->hDC, oldFont);
            }
            return TRUE;
        }
        if (item != nullptr &&
            (item->CtlID == IDC_ABOUT_SEPARATOR || item->CtlID == IDC_SETTINGS_FOOTER_DIVIDER)) {
            FillSolid(item->hDC, item->rcItem, kSettingsBorder);
            return TRUE;
        }
        if (item != nullptr && IsSettingsCheckbox(static_cast<int>(item->CtlID))) {
            DrawSettingsCheckbox(dialog, *item);
            return TRUE;
        }
        if (item != nullptr && IsSettingsButton(static_cast<int>(item->CtlID))) {
            DrawSettingsButton(dialog, *item);
            return TRUE;
        }
        if (item != nullptr && item->CtlID == IDC_ABOUT_ICON) {
            // 自绘图标：按控件尺寸加载对应大小的图标资源，避免放大发虚。
            FillSolid(item->hDC, item->rcItem, kSettingsPanel);
            const int width = item->rcItem.right - item->rcItem.left;
            const int height = item->rcItem.bottom - item->rcItem.top;
            const HICON icon = static_cast<HICON>(LoadImageW(AppInstance(),
                MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, width, height, LR_DEFAULTCOLOR));
            if (icon != nullptr) {
                DrawIconEx(item->hDC, item->rcItem.left, item->rcItem.top, icon, width, height,
                    0, nullptr, DI_NORMAL);
                DestroyIcon(icon);
            }
            return TRUE;
        }
        break;
    }
    case WM_COMMAND: {
        WORD id = LOWORD(wParam);
        WORD code = HIWORD(wParam);
        SettingsHost* host = Host(dialog);
        if (code == BN_CLICKED && IsSettingsCheckbox(id)) {
            const HWND checkbox = GetDlgItem(dialog, id);
            const LRESULT state = SendMessageW(checkbox, BM_GETCHECK, 0, 0);
            SendMessageW(checkbox, BM_SETCHECK,
                state == BST_CHECKED ? BST_UNCHECKED : BST_CHECKED, 0);
        }
        if (id == IDC_SETTINGS_NAV && code == LBN_SELCHANGE) {
            HWND nav = GetDlgItem(dialog, IDC_SETTINGS_NAV);
            int sel = nav != nullptr ? static_cast<int>(SendMessageW(nav, LB_GETCURSEL, 0, 0)) : 0;
            if (sel < 0) {
                sel = 0;
            }
            ShowPage(dialog, sel);
            return TRUE;
        }
        if (id == IDC_ABOUT_EMAIL_LINK || id == IDC_SETTINGS_EMAIL_LINK ||
            id == IDC_ABOUT_AUTHOR) {
            ShellExecuteW(dialog, L"open", L"mailto:zsfks@qq.com", nullptr, nullptr, SW_SHOWNORMAL);
            return TRUE;
        }
        if (id == IDC_ABOUT_WEBSITE_LINK || id == IDC_SETTINGS_WEBSITE_LINK) {
            ShellExecuteW(dialog, L"open", L"https://www.zsfks.top/player.php", nullptr, nullptr, SW_SHOWNORMAL);
            return TRUE;
        }
        if (host == nullptr) {
            break;
        }
        AppSettings& s = host->MutableSettings();
        // 点击色块：直接为对应歌词的起点 / 中间 / 终点颜色选色。
        const LyricsColorEntry* colorEntry = FindColorEntry(static_cast<int>(id));
        if (colorEntry != nullptr && code == BN_CLICKED) {
            COLORREF color = ColorOfEntry(s, *colorEntry);
            if (PickColor(dialog, color)) {
                SetColorOfEntry(s, *colorEntry, color);
                if (colorEntry->category == 1) {
                    host->ApplyDesktopLyrics();
                } else {
                    host->ApplyLyricsColors();
                }
                host->SaveSettingsNow();
                InvalidateColorSwatches(dialog);
            }
            return TRUE;
        }
        switch (id) {
        case IDC_ML_ADD: {
            std::wstring folder = PickFolder(dialog);
            if (!folder.empty()) {
                bool exists = false;
                for (const std::wstring& f : s.mediaLibraryFolders) {
                    if (CompareStringOrdinal(f.c_str(), -1, folder.c_str(), -1, TRUE) == CSTR_EQUAL) {
                        exists = true;
                        break;
                    }
                }
                if (!exists) {
                    s.mediaLibraryFolders.push_back(folder);
                    host->ApplyMediaLibrary();
                    InitMediaPage(dialog);
                    host->SaveSettingsNow();
                }
            }
            return TRUE;
        }
        case IDC_ML_REMOVE: {
            HWND list = GetDlgItem(dialog, IDC_ML_FOLDER_LIST);
            int sel = list != nullptr ? static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0)) : -1;
            if (sel >= 0 && sel < static_cast<int>(s.mediaLibraryFolders.size())) {
                s.mediaLibraryFolders.erase(s.mediaLibraryFolders.begin() + sel);
                host->ApplyMediaLibrary();
                InitMediaPage(dialog);
                host->SaveSettingsNow();
            }
            return TRUE;
        }
        case IDC_ML_AUTO_UPDATE: {
            s.mediaLibraryAutoUpdate = IsDlgButtonChecked(dialog, IDC_ML_AUTO_UPDATE) == BST_CHECKED;
            host->ApplyMediaLibrary();
            host->SaveSettingsNow();
            return TRUE;
        }
        case IDC_ML_ADD_TO_PLAYLIST: {
            host->AddMediaLibraryToPlaylist();
            RefreshMediaCount(dialog);
            host->SaveSettingsNow();
            return TRUE;
        }
        case IDC_LRC_DESKTOP:
            s.desktopLyrics.visible = IsDlgButtonChecked(dialog, IDC_LRC_DESKTOP) == BST_CHECKED;
            host->ApplyDesktopLyrics();
            SyncLyricsChecks(dialog, s);
            host->SaveSettingsNow();
            return TRUE;
        case IDC_LRC_LOCK:
            s.desktopLyrics.locked = IsDlgButtonChecked(dialog, IDC_LRC_LOCK) == BST_CHECKED;
            host->ApplyDesktopLyrics();
            host->SaveSettingsNow();
            return TRUE;
        case IDC_LRC_COLOR:
        case IDC_LRC_DESKTOP_COLOR:
        case IDC_LRC_FULL_COLOR:
            // 颜色按钮仅作标题，具体颜色在下方起点 / 中间 / 终点色块中点击设置。
            return TRUE;
        case IDC_LRC_AUTOFIT:
            s.lyricsAutoFit = IsDlgButtonChecked(dialog, IDC_LRC_AUTOFIT) == BST_CHECKED;
            host->ApplyLyricsAutoFit();
            host->SaveSettingsNow();
            return TRUE;
        case IDC_LRC_FULLSCREEN:
            s.lyricsFullscreen = IsDlgButtonChecked(dialog, IDC_LRC_FULLSCREEN) == BST_CHECKED;
            host->ApplyFullscreen();
            SyncLyricsChecks(dialog, s);
            host->SaveSettingsNow();
            return TRUE;
        case IDC_LRC_SINGLE_LINE:
            s.lyricsSingleLine = IsDlgButtonChecked(dialog, IDC_LRC_SINGLE_LINE) == BST_CHECKED;
            host->ApplyLyricsFonts();
            host->SaveSettingsNow();
            return TRUE;
        case IDC_LRC_KARAOKE:
            s.lyricsKaraoke = IsDlgButtonChecked(dialog, IDC_LRC_KARAOKE) == BST_CHECKED;
            host->ApplyLyricsFonts();
            host->SaveSettingsNow();
            return TRUE;
        case IDC_TOOL_CONVERT:
            host->OpenConvertDialog();
            return TRUE;
        case IDC_TOOL_ASSOCIATE:
            host->OpenFileAssociation();
            return TRUE;
        case IDC_PLAY_FADE:
            s.fadeEnabled = IsDlgButtonChecked(dialog, IDC_PLAY_FADE) == BST_CHECKED;
            host->SaveSettingsNow();
            return TRUE;
        case IDC_PLAY_AUTOPLAY:
            s.autoPlayOnStartup = IsDlgButtonChecked(dialog, IDC_PLAY_AUTOPLAY) == BST_CHECKED;
            host->SaveSettingsNow();
            return TRUE;
        case IDC_SETTINGS_DEFAULTS: {
            const int answer = MessageBoxW(dialog,
                L"确定要将全部设置恢复为默认值吗？\n将保留播放列表和媒体库，歌词样式与窗口布局会恢复默认。",
                L"全部设置默认值", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
            if (answer == IDYES) {
                if (SettingsHost* defaultsHost = Host(dialog)) {
                    defaultsHost->ApplyAllDefaults();
                }
                DestroyWindow(dialog);
            }
            return TRUE;
        }
        case IDOK:
        case IDCANCEL:
            host->SaveSettingsNow();
            DestroyWindow(dialog);
            return TRUE;
        default:
            break;
        }
        break;
    }
    case WM_MOVING:
        ui::SnapRectToPlayerWindows(dialog, reinterpret_cast<RECT*>(lParam));
        return TRUE;
    case WM_CTLCOLORDLG: {
        const HDC dc = reinterpret_cast<HDC>(wParam);
        SetDCBrushColor(dc, kSettingsChrome);
        return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
    }
    case WM_ERASEBKGND: {
        const HDC dc = reinterpret_cast<HDC>(wParam);
        RECT client{};
        GetClientRect(dialog, &client);
        FillSolid(dc, client, kSettingsChrome);
        return TRUE;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        const HWND control = reinterpret_cast<HWND>(lParam);
        const HDC dc = reinterpret_cast<HDC>(wParam);
        const COLORREF area = IsContentControl(dialog, control) ? kSettingsPanel : kSettingsChrome;
        SetTextColor(dc, kSettingsText);
        SetBkColor(dc, area);
        SetDCBrushColor(dc, area);
        return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
    }
    case WM_CTLCOLORSTATIC: {
        const HWND control = reinterpret_cast<HWND>(lParam);
        const HDC dc = reinterpret_cast<HDC>(wParam);
        const bool content = IsContentControl(dialog, control);
        const COLORREF area = content ? kSettingsPanel : kSettingsChrome;
        if (control == GetDlgItem(dialog, IDC_ABOUT_TITLE) ||
            control == GetDlgItem(dialog, IDC_ABOUT_BRIEF)) {
            SetTextColor(dc, kSettingsAccent);
        } else if (control == GetDlgItem(dialog, IDC_ABOUT_EMAIL_LINK) ||
            control == GetDlgItem(dialog, IDC_ABOUT_WEBSITE_LINK) ||
            control == GetDlgItem(dialog, IDC_SETTINGS_EMAIL_LINK) ||
            control == GetDlgItem(dialog, IDC_SETTINGS_WEBSITE_LINK) ||
            control == GetDlgItem(dialog, IDC_ABOUT_AUTHOR)) {
            SetTextColor(dc, kSettingsAccent);
        } else if (control == GetDlgItem(dialog, IDC_ML_HINT) ||
            control == GetDlgItem(dialog, IDC_TOOL_HINT)) {
            SetTextColor(dc, kSettingsMuted);
        } else {
            SetTextColor(dc, kSettingsText);
        }
        SetBkMode(dc, control == GetDlgItem(dialog, IDC_SHORTCUT_INFO) ? OPAQUE : TRANSPARENT);
        SetBkColor(dc, area);
        SetDCBrushColor(dc, area);
        return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
    }
    case WM_CTLCOLORBTN: {
        const HWND control = reinterpret_cast<HWND>(lParam);
        const HDC dc = reinterpret_cast<HDC>(wParam);
        const COLORREF area = IsContentControl(dialog, control) ? kSettingsPanel : kSettingsChrome;
        SetTextColor(dc, kSettingsText);
        SetBkColor(dc, area);
        SetBkMode(dc, TRANSPARENT);
        SetDCBrushColor(dc, area);
        return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
    }
    case WM_SETCURSOR: {
        POINT point{};
        GetCursorPos(&point);
        ScreenToClient(dialog, &point);
        if (IsPointInControlText(dialog, IDC_SETTINGS_EMAIL_LINK, point) ||
            IsPointInControlText(dialog, IDC_SETTINGS_WEBSITE_LINK, point) ||
            IsPointInControlText(dialog, IDC_ABOUT_EMAIL_LINK, point) ||
            IsPointInControlText(dialog, IDC_ABOUT_WEBSITE_LINK, point) ||
            IsPointInControlText(dialog, IDC_ABOUT_AUTHOR, point)) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        }
        break;
    }
    case WM_LBUTTONDOWN: {
        POINT point{ static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)) };
        if (IsPointInControlText(dialog, IDC_SETTINGS_EMAIL_LINK, point) ||
            IsPointInControlText(dialog, IDC_ABOUT_EMAIL_LINK, point) ||
            IsPointInControlText(dialog, IDC_ABOUT_AUTHOR, point)) {
            ShellExecuteW(dialog, L"open", L"mailto:zsfks@qq.com", nullptr, nullptr, SW_SHOWNORMAL);
            return TRUE;
        }
        if (IsPointInControlText(dialog, IDC_SETTINGS_WEBSITE_LINK, point) ||
            IsPointInControlText(dialog, IDC_ABOUT_WEBSITE_LINK, point)) {
            ShellExecuteW(dialog, L"open", L"https://www.zsfks.top/player.php", nullptr, nullptr, SW_SHOWNORMAL);
            return TRUE;
        }
        break;
    }
    case WM_HSCROLL: {
        SettingsHost* host = Host(dialog);
        if (host == nullptr) {
            break;
        }
        AppSettings& settings = host->MutableSettings();
        const HWND source = reinterpret_cast<HWND>(lParam);
        HandleLyricSizeScroll(dialog, host, wParam, source, IDC_LRC_FONTSIZE, IDC_LRC_FONTSIZE_VAL,
            12, 48, &settings.desktopLyrics.fontSize, true);
        HandleLyricSizeScroll(dialog, host, wParam, source, IDC_LRC_PANEL_FONTSIZE, IDC_LRC_PANEL_FONTSIZE_VAL,
            12, 28, &settings.panelLyricsFontSize, false);
        HandleLyricSizeScroll(dialog, host, wParam, source, IDC_LRC_FULL_FONTSIZE, IDC_LRC_FULL_FONTSIZE_VAL,
            12, 48, &settings.fullscreenLyricsFontSize, false);
        HWND spacingTrack = GetDlgItem(dialog, IDC_LRC_LINE_SPACING);
        if (spacingTrack != nullptr && source == spacingTrack) {
            const int pos = std::clamp(static_cast<int>(SendMessageW(spacingTrack, TBM_GETPOS, 0, 0)), 0, 16);
            settings.lyricsLineSpacing = pos;
            SetDlgItemTextW(dialog, IDC_LRC_LINE_SPACING_VAL, (std::to_wstring(pos) + L" 像素").c_str());
            host->ApplyLyricsFonts();
            if (LOWORD(wParam) != TB_THUMBTRACK) {
                host->SaveSettingsNow();
            }
        }
        HWND paddingTrack = GetDlgItem(dialog, IDC_LRC_PADDING_X);
        if (paddingTrack != nullptr && source == paddingTrack) {
            const int pos = std::clamp(static_cast<int>(SendMessageW(paddingTrack, TBM_GETPOS, 0, 0)), 0, 300);
            settings.lyricsPaddingX = pos;
            SetDlgItemTextW(dialog, IDC_LRC_PADDING_X_VAL, (std::to_wstring(pos) + L" 像素").c_str());
            host->ApplyLyricsFonts();
            if (LOWORD(wParam) != TB_THUMBTRACK) {
                host->SaveSettingsNow();
            }
        }
        HWND fadeTrack = GetDlgItem(dialog, IDC_PLAY_FADE_DURATION);
        if (fadeTrack != nullptr && source == fadeTrack) {
            const int pos = std::clamp(static_cast<int>(SendMessageW(fadeTrack, TBM_GETPOS, 0, 0)), 0, 2000);
            settings.fadeDurationMs = pos;
            SetDlgItemTextW(dialog, IDC_PLAY_FADE_DURATION_VAL, (std::to_wstring(pos) + L" 毫秒").c_str());
            if (LOWORD(wParam) != TB_THUMBTRACK) {
                host->SaveSettingsNow();
            }
        }
        return TRUE;
    }
    case WM_DESTROY: {
        const HWND linkTip = reinterpret_cast<HWND>(RemovePropW(dialog, LinkTooltipProperty));
        if (linkTip != nullptr) {
            DestroyWindow(linkTip);
        }
        const wchar_t* properties[] = { HeaderFontProperty, TitleFontProperty, BriefFontProperty };
        for (const wchar_t* property : properties) {
            const HFONT font = reinterpret_cast<HFONT>(RemovePropW(dialog, property));
            if (font != nullptr) {
                DeleteObject(font);
            }
        }
        if (SettingsHost* host = Host(dialog)) {
            host->SetSettingsDialog(nullptr);
        }
        // 非模态对话框：关闭后恢复主窗口，保持原来的“设置期间不可操作播放器”体验。
        const HWND owner = GetParent(dialog);
        if (owner != nullptr) {
            EnableWindow(owner, TRUE);
            // 关闭后把前台/焦点交还播放器，避免按 F12 关闭后按键不再生效。
            SetForegroundWindow(owner);
            SetActiveWindow(owner);
        }
        break;
    }
    case WM_CLOSE:
        DestroyWindow(dialog);
        return TRUE;
    default:
        break;
    }
    return FALSE;
}

} // namespace

void ShowSettingsDialog(HINSTANCE instance, HWND parent, SettingsHost* host) {
    // 使用非模态对话框，让按键消息继续走主消息循环，设置打开时快捷键依然生效。
    const HWND dialog = CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_SETTINGS_DIALOG), parent,
        SettingsDialogProc, reinterpret_cast<LPARAM>(host));
    if (dialog == nullptr) {
        return;
    }
    if (parent != nullptr) {
        EnableWindow(parent, FALSE);
    }
    ShowWindow(dialog, SW_SHOW);
    SetForegroundWindow(dialog);
}

void RefreshSettingsDialogMediaCount(HWND dialog) {
    if (dialog != nullptr && IsWindow(dialog)) {
        RefreshMediaCount(dialog);
    }
}

} // namespace lockking
