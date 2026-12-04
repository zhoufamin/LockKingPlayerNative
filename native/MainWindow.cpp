#include "MainWindow.h"

#include <windowsx.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <initializer_list>
#include <system_error>

#include "MediaEnginePlayer.h"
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
constexpr int SeekRange = 1000;
constexpr COLORREF ChromeColor = RGB(7, 30, 52);
constexpr COLORREF TitleIconColor = RGB(102, 220, 255);
constexpr COLORREF PanelColor = RGB(10, 36, 59);
constexpr COLORREF PanelTitleColor = RGB(15, 45, 72);
constexpr COLORREF PanelBorderColor = RGB(43, 83, 113);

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
    const auto getDpi = reinterpret_cast<GetDpi>(GetProcAddress(user32, "GetDpiForSystem"));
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
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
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

constexpr wchar_t HandCursorPreviousProcProperty[] = L"LockKingHandCursorPreviousProc";

LRESULT CALLBACK HandCursorProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_SETCURSOR && IsWindowEnabled(hwnd)) {
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return TRUE;
    }
    const auto previous = reinterpret_cast<WNDPROC>(GetPropW(hwnd, HandCursorPreviousProcProperty));
    return CallWindowProcW(previous, hwnd, message, wParam, lParam);
}

void SubclassHandCursor(HWND window) {
    if (GetPropW(window, HandCursorPreviousProcProperty) != nullptr) {
        return;
    }
    const LONG_PTR previous = GetWindowLongPtrW(window, GWLP_WNDPROC);
    SetPropW(window, HandCursorPreviousProcProperty, reinterpret_cast<HANDLE>(previous));
    SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&HandCursorProc));
}

BOOL CALLBACK ComboChildCursorEnum(HWND child, LPARAM) {
    SubclassHandCursor(child);
    return TRUE;
}

void UseHandCursorForCombo(HWND combo) {
    SubclassHandCursor(combo);
    EnumChildWindows(combo, ComboChildCursorEnum, 0);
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
        const auto* name = reinterpret_cast<const std::wstring*>(lParam);
        SetDlgItemTextW(dialog, IDC_PLAYLIST_NAME_EDIT, name->c_str());
        SendDlgItemMessageW(dialog, IDC_PLAYLIST_NAME_EDIT, EM_LIMITTEXT, 128, 0);
        SubclassHandCursor(GetDlgItem(dialog, IDOK));
        SubclassHandCursor(GetDlgItem(dialog, IDCANCEL));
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
        const HICON icon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP_ICON));
        SendMessageW(dialog, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
        SendMessageW(dialog, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
        SubclassHandCursor(GetDlgItem(dialog, IDC_ABOUT_WEBSITE));
        SubclassHandCursor(GetDlgItem(dialog, IDC_ABOUT_EMAIL));
        SubclassHandCursor(GetDlgItem(dialog, IDOK));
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
                L"https://www.zsfks.top/" : L"mailto:zsfks@qq.com";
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

} // namespace

MainWindow::MainWindow()
    : settingsStore_(), settings_(settingsStore_.Load()) {
}

MainWindow::~MainWindow() {
    if (audio_) {
        audio_->Shutdown();
        audio_.reset();
    }
    DeleteFonts();
}

bool MainWindow::Create(HINSTANCE instance) {
    instance_ = instance;
    dpi_ = GetSystemDpiSafe();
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

    const int width = ui::Scale(270, dpi_);
    const int height = ui::Scale(168, dpi_);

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
        if (!combo && (parent == hwnd_ || parent == lyricsWindow_ || parent == playlistWindow_ ||
            parent == equalizerWindow_)) {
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

    if (message.message == WM_MOUSEWHEEL &&
        (message.hwnd == playlistBox_ || message.hwnd == playlistWindow_)) {
        hoveredPlaylistItem_ = -1;
        UpdatePlaylistTooltip(-1);
        const int top = static_cast<int>(SendMessageW(playlistBox_, LB_GETTOPINDEX, 0, 0));
        const int direction = GET_WHEEL_DELTA_WPARAM(message.wParam) > 0 ? -1 : 1;
        SetPlaylistTopIndex(top + direction * 3);
        return true;
    }

    if (message.message == WM_KEYDOWN) {
        const bool control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (control && message.wParam == 'O') {
            AddFilesDialog();
            return true;
        }
        if (control && message.wParam == VK_LEFT) {
            PlayPrevious();
            return true;
        }
        if (control && message.wParam == VK_RIGHT) {
            PlayNext();
            return true;
        }
        if (control && message.wParam == 'S') {
            StopPlayback();
            return true;
        }
        if (control && message.wParam == 'M') {
            settings_.isMuted = !settings_.isMuted;
            audio_->SetMuted(settings_.isMuted);
            UpdateTransportState();
            return true;
        }
        if (control && (message.wParam == VK_UP || message.wParam == VK_DOWN)) {
            const int change = message.wParam == VK_UP ? 5 : -5;
            settings_.volume = std::clamp(settings_.volume + change, 0, 100);
            SendMessageW(volumeSlider_, TBM_SETPOS, TRUE, settings_.volume);
            UpdateVolumeFromSlider();
            return true;
        }
        if (message.wParam == VK_SPACE && GetFocus() != modeCombo_ && GetFocus() != logoButton_ &&
            GetFocus() != equalizerEnabledButton_ && GetFocus() != equalizerPresetCombo_) {
            TogglePlayback();
            return true;
        }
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
            if (point.y >= 0 && point.y < ui::Scale(20, dpi_) &&
                point.x >= 0 && point.x < ui::Scale(22, dpi_)) {
                return useHand();
            }
            if (point.x >= 0 && point.x < ui::Scale(64, dpi_) && point.y >= ui::Scale(20, dpi_)) {
                const int index = (point.y - ui::Scale(20, dpi_)) / ui::Scale(22, dpi_);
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

    case WM_MOUSEACTIVATE:
        return hwnd == self->equalizerWindow_ ? MA_ACTIVATE : MA_NOACTIVATE;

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
            if (hwnd == self->playlistWindow_ && point.x >= 0 && point.x < ui::Scale(22, self->dpi_)) {
                return HTCLIENT;
            }
            return point.x >= client.right - ui::Scale(22, self->dpi_) ? HTCLIENT : HTCAPTION;
        }
        return HTCLIENT;
    }

    case WM_LBUTTONDOWN: {
        const int x = GET_X_LPARAM(lParam);
        const int y = GET_Y_LPARAM(lParam);
        RECT client{};
        GetClientRect(hwnd, &client);
        if (y < ui::Scale(20, self->dpi_) && x >= client.right - ui::Scale(22, self->dpi_)) {
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        if (hwnd == self->playlistWindow_ && y >= 0 && y < ui::Scale(20, self->dpi_) &&
            x >= 0 && x < ui::Scale(22, self->dpi_)) {
            self->CreatePlaylist();
            return 0;
        }
        if (hwnd == self->playlistWindow_ && x >= 0 && x < ui::Scale(64, self->dpi_) &&
            y >= ui::Scale(20, self->dpi_)) {
            const int index = (y - ui::Scale(20, self->dpi_)) / ui::Scale(22, self->dpi_);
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
                const int y = GET_Y_LPARAM(lParam) - self->playlistScrollGrabOffset_ - track.top;
                const int top = static_cast<int>(static_cast<long long>(y) * maxTop / travel);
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
        HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO monitorInfo{ sizeof(monitorInfo) };
        RECT workArea{};
        if (!GetMonitorInfoW(monitor, &monitorInfo)) {
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
        } else {
            workArea = monitorInfo.rcWork;
        }
        const int threshold = ui::Scale(12, self->dpi_);
        const auto snap = [threshold](int value, std::initializer_list<int> candidates) {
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
        position->x = snap(position->x, { mainBounds.left, mainBounds.right,
            mainBounds.left - position->cx, mainBounds.right - position->cx,
            workArea.left, workArea.right - position->cx });
        position->y = snap(position->y, { mainBounds.top, mainBounds.bottom,
            mainBounds.top - position->cy, mainBounds.bottom - position->cy,
            workArea.top, workArea.bottom - position->cy });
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

    case WM_EXITSIZEMOVE: {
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
        if (self->hwnd_ != nullptr && !self->closing_) {
            return SendMessageW(self->hwnd_, message, wParam, lParam);
        }
        return 0;

    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        if (hwnd == self->lyricsWindow_) {
            self->lyricsWindow_ = nullptr;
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
    std::array<bool, 3> visible{ true, true, false };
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
        ToggleMiniMode();
        if (settings_.miniLyricsWindow) {
            visible[static_cast<std::size_t>(PanelKind::Lyrics)] = settings_.miniLyricsWindow->visible;
        }
        panelsBeforeMini_ = visible;
        if (settings_.miniWindowX && settings_.miniWindowY) {
            RECT current{};
            GetWindowRect(hwnd_, &current);
            const RECT desired{ *settings_.miniWindowX, *settings_.miniWindowY,
                *settings_.miniWindowX + Width(current), *settings_.miniWindowY + Height(current) };
            HMONITOR miniMonitor = MonitorFromRect(&desired, MONITOR_DEFAULTTONEAREST);
            MONITORINFO miniInfo{ sizeof(miniInfo) };
            RECT workArea{};
            if (miniMonitor != nullptr && GetMonitorInfoW(miniMonitor, &miniInfo)) {
                workArea = miniInfo.rcWork;
            } else {
                SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
            }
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
    }
}

void MainWindow::ShowPanel(PanelKind kind, bool show) {
    HWND panel = PanelHandle(kind);
    if (panel == nullptr || closing_) {
        return;
    }
    if (!show) {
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
        UpdatePanelAttachment(kind, bounds);
    }
    ShowWindow(panel, SW_SHOWNA);
    SetWindowPos(panel, settings_.alwaysOnTop ? HWND_TOPMOST : HWND_TOP,
        0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (kind == PanelKind::Lyrics) {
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

    NOTIFYICONDATAW data{ sizeof(data) };
    data.hWnd = hwnd_;
    data.uID = IDI_APP_ICON;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    data.uCallbackMessage = WmAppTrayIcon;
    data.hIcon = icon_;
    wcscpy_s(data.szTip, AppTitle);
    minimizedToTray_ = true;
    if (!Shell_NotifyIconW(NIM_ADD, &data)) {
        minimizedToTray_ = false;
        ShowWindow(hwnd_, SW_MINIMIZE);
        return;
    }
    trayIconVisible_ = true;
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
    HMONITOR monitor = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo{ sizeof(monitorInfo) };
    RECT workArea{};
    if (!GetMonitorInfoW(monitor, &monitorInfo)) {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    } else {
        workArea = monitorInfo.rcWork;
    }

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
    playlistWindow_ = createPanel(PanelKind::Playlist, L"播放列表", 270, 110);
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
    SendMessageW(equalizerPresetCombo_, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), ui::Scale(13, dpi_));
    SendMessageW(equalizerPresetCombo_, CB_SETITEMHEIGHT, 0, ui::Scale(17, dpi_));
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
        if (skin_.IsLoaded()) {
            MoveControl(playlistBox_, ui::Scale(7, dpi_), ui::Scale(51, dpi_),
                std::max(0L, client.right - static_cast<LONG>(ui::Scale(14, dpi_))),
                std::max(0L, client.bottom - static_cast<LONG>(ui::Scale(58, dpi_))));
        } else {
            const int titleHeight = ui::Scale(20, dpi_);
            const int border = ui::Scale(4, dpi_);
            const int scrollWidth = ui::Scale(6, dpi_);
            const int scrollGap = ui::Scale(2, dpi_);
            const int sidebarWidth = ui::Scale(64, dpi_);
            MoveControl(playlistBox_, sidebarWidth, titleHeight,
                std::max(0L, client.right - static_cast<LONG>(sidebarWidth + border + scrollWidth + scrollGap)),
                std::max(0L, client.bottom - static_cast<LONG>(titleHeight + border)));
        }
    } else if (panel == equalizerWindow_) {
        LayoutEqualizer();
    } else if (panel == lyricsWindow_) {
        if (miniMode_) {
            settings_.miniLyricsWidth = std::max(ui::Scale(200, dpi_), static_cast<int>(client.right));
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
    return std::max(1, (static_cast<int>(client.bottom) + std::max(1, itemHeight) - 1) /
        std::max(1, itemHeight));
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
    const int border = ui::Scale(4, dpi_);
    const int width = ui::Scale(6, dpi_);
    return RECT{ client.right - border - width, ui::Scale(24, dpi_),
        client.right - border, std::max(ui::Scale(24, dpi_), static_cast<int>(client.bottom) - border) };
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
    MoveControl(equalizerEnabledButton_, ui::Scale(10, dpi_), ui::Scale(29, dpi_),
        ui::Scale(13, dpi_), ui::Scale(13, dpi_));
    MoveControl(equalizerPresetCombo_, ui::Scale(28, dpi_), ui::Scale(26, dpi_),
        ui::Scale(82, dpi_), ui::Scale(200, dpi_));
    MoveControl(equalizerResetButton_, ui::Scale(118, dpi_), ui::Scale(27, dpi_),
        ui::Scale(16, dpi_), ui::Scale(16, dpi_));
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
        ui::FillGradient(dc, client, PanelColor, PanelColor, true);
        HPEN borderPen = CreatePen(PS_SOLID, 1, PanelBorderColor);
        const HGDIOBJ oldPen = SelectObject(dc, borderPen);
        const HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
        Rectangle(dc, 0, 0, client.right, client.bottom);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(borderPen);
        RECT line{ ui::Scale(8, dpi_), 0, client.right - ui::Scale(8, dpi_), client.bottom };
        ui::DrawText(dc, currentLyric_, lyricFont_, line, RGB(225, 249, 255),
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
            ui::FillGradient(dc, client, RGB(0, 0, 0), RGB(0, 0, 0), true);
            RECT header{ 0, 0, client.right, ui::Scale(51, dpi_) };
            panelSkinPainted = skin_.DrawRegion(panelSkin, dc, header, RECT{ 0, 0, 270, 51 });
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
        }
        RECT titleRect{ ui::Scale(panel == playlistWindow_ ? 26 : 8, dpi_), 0,
            client.right - ui::Scale(25, dpi_), titleHeight };
        ui::DrawText(dc, title, boldFont_, titleRect, RGB(220, 239, 250),
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        RECT closeRect{ client.right - ui::Scale(22, dpi_), 0, client.right, titleHeight };
        ui::DrawText(dc, L"×", normalFont_, closeRect, RGB(166, 218, 239),
            DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        HPEN titlePen = CreatePen(PS_SOLID, 1, PanelBorderColor);
        const HGDIOBJ oldTitlePen = SelectObject(dc, titlePen);
        MoveToEx(dc, 0, titleHeight, nullptr);
        LineTo(dc, client.right, titleHeight);
        SelectObject(dc, oldTitlePen);
        DeleteObject(titlePen);
    }

    if (skin_.IsLoaded()) {
        const bool topmost = (GetWindowLongPtrW(panel, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        if (panel == lyricsWindow_ || panel == playlistWindow_) {
            RECT pin{ client.right - ui::Scale(40, dpi_), ui::Scale(4, dpi_),
                client.right - ui::Scale(23, dpi_), ui::Scale(23, dpi_) };
            skin_.DrawFrame(L"ontop", dc, pin, topmost ? 2 : 0);
        }
        if (panel == lyricsWindow_) {
            RECT desk{ client.right - ui::Scale(58, dpi_), ui::Scale(4, dpi_),
                client.right - ui::Scale(41, dpi_), ui::Scale(23, dpi_) };
            skin_.DrawFrame(L"desklrc", dc, desk, 0);
        }
        if (panel == playlistWindow_) {
            RECT toolbar{ ui::Scale(6, dpi_), ui::Scale(29, dpi_), ui::Scale(230, dpi_), ui::Scale(45, dpi_) };
            skin_.DrawBackground(L"playlist_toolbar", dc, toolbar);
        }
        if (panel == equalizerWindow_) {
            RECT close{ client.right - ui::Scale(22, dpi_), ui::Scale(4, dpi_),
                client.right - ui::Scale(5, dpi_), ui::Scale(23, dpi_) };
            skin_.DrawFrame(L"exit", dc, close, 0);
        }
    }

    if (panel == lyricsWindow_) {
        const COLORREF lyricSide = skin_.IsLoaded() ? RGB(0, 128, 192) : RGB(115, 157, 181);
        const COLORREF lyricCurrent = skin_.IsLoaded() ? RGB(0, 255, 0) : RGB(225, 249, 255);
        const int top = ui::Scale(skin_.IsLoaded() ? 29 : 24, dpi_);
        const int bottom = client.bottom - ui::Scale(4, dpi_);
        const int rowHeight = ui::Scale(36, dpi_);
        const int rowCount = std::max(1, (bottom - top) / rowHeight);
        const int currentRow = rowCount / 2;
        const int gridTop = top + std::max(0, (bottom - top - rowCount * rowHeight) / 2);
        const int centerIndex = std::max(0, lastLyricIndex_);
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
            ui::DrawText(dc, *text, current ? lyricFont_ : normalFont_, line,
                current ? lyricCurrent : lyricSide,
                DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        }
    } else if (panel == equalizerWindow_) {
        RECT range{ client.right - ui::Scale(130, dpi_), ui::Scale(26, dpi_),
            client.right - ui::Scale(10, dpi_), ui::Scale(44, dpi_) };
        ui::DrawText(dc, L"±12 dB", monoFont_, range, RGB(126, 199, 230),
            DT_RIGHT | DT_SINGLELINE | DT_VCENTER);

        const int sliderTop = ui::Scale(56, dpi_);
        const int sliderBottom = ui::Scale(134, dpi_);
        HPEN gridPen = CreatePen(PS_SOLID, 1, RGB(31, 68, 95));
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
        HPEN zeroPen = CreatePen(PS_SOLID, 1, RGB(48, 104, 139));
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
            ui::DrawText(dc, gainText, monoFont_, gain, RGB(102, 220, 255),
                DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        }
    } else if (panel == playlistWindow_ && !skin_.IsLoaded()) {
        const int sidebarWidth = ui::Scale(64, dpi_);
        const int rowHeight = ui::Scale(22, dpi_);
        const int titleHeight = ui::Scale(20, dpi_);
        for (std::size_t index = 0; index < settings_.playlists.size(); ++index) {
            RECT row{ 1, titleHeight + static_cast<int>(index) * rowHeight,
                sidebarWidth - 1, titleHeight + (static_cast<int>(index) + 1) * rowHeight };
            if (row.top >= client.bottom - 1) {
                break;
            }
            const bool active = static_cast<int>(index) == currentPlaylistIndex_;
            if (active) {
                const HBRUSH activeBrush = CreateSolidBrush(RGB(30, 113, 178));
                FillRect(dc, &row, activeBrush);
                DeleteObject(activeBrush);
            }
            RECT name = row;
            name.left += ui::Scale(5, dpi_);
            name.right -= ui::Scale(3, dpi_);
            ui::DrawText(dc, settings_.playlists[index].name, normalFont_, name,
                active ? RGB(255, 255, 255) : RGB(166, 218, 239),
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        }
        HPEN dividerPen = CreatePen(PS_SOLID, 1, PanelBorderColor);
        const HGDIOBJ oldDividerPen = SelectObject(dc, dividerPen);
        MoveToEx(dc, sidebarWidth - 1, titleHeight, nullptr);
        LineTo(dc, sidebarWidth - 1, client.bottom - 1);
        SelectObject(dc, oldDividerPen);
        DeleteObject(dividerPen);

        playlistPaintedTop_ = static_cast<int>(SendMessageW(playlistBox_, LB_GETTOPINDEX, 0, 0));
        RECT thumb = PlaylistScrollThumb();
        if (thumb.bottom > thumb.top) {
            InflateRect(&thumb, -ui::Scale(1, dpi_), 0);
            const HBRUSH thumbBrush = CreateSolidBrush(RGB(44, 145, 200));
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

    case WmAppClearFocus: {
        HWND target = reinterpret_cast<HWND>(lParam);
        SetFocus(target != nullptr && IsWindow(target) ? target : hwnd_);
        return 0;
    }

    case WmAppTrayIcon:
        if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
            RestoreFromTray();
        }
        return 0;

    case WM_NCPAINT:
        return 0;

    case WM_NCCALCSIZE:
        if (wParam == TRUE) {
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
        if (PtInRect(&titleRect_, point)) {
            HWND child = WindowFromPoint(screen);
            if (child != nullptr && child != hwnd_) {
                return HTCLIENT;
            }
            return HTCAPTION;
        }
        return HTCLIENT;
    }

    case WM_LBUTTONDOWN: {
        POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        if (icon_ != nullptr) {
            const int iconX = skin_.IsLoaded() ? (miniMode_ ? 2 : 6) : (miniMode_ ? 3 : 8);
            RECT iconRect{ titleRect_.left + ui::Scale(iconX, dpi_), titleRect_.top + ui::Scale(4, dpi_),
                titleRect_.left + ui::Scale(iconX + 16, dpi_), titleRect_.top + ui::Scale(20, dpi_) };
            if (PtInRect(&iconRect, point)) {
                ShowLogoMenu();
                return 0;
            }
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
        info->ptMinTrackSize.x = ui::Scale(miniMode_ ? 200 : 270, dpi_);
        info->ptMinTrackSize.y = ui::Scale(miniMode_ ? 25 : 168, dpi_);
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
            SetBkColor(controlDc, PanelColor);
            SetTextColor(controlDc, RGB(166, 218, 239));
            SetDCBrushColor(controlDc, PanelColor);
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
            SetDCBrushColor(controlDc, skin_.IsLoaded() ? RGB(210, 227, 240) :
                equalizerSlider ? PanelColor : ChromeColor);
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
    }
        break;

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
                return 0;
            case IDC_EQUALIZER_RESET:
                ApplyEqualizerPreset(2);
                return 0;
            case IDC_EQUALIZER_ENABLED:
                settings_.equalizerEnabled = !settings_.equalizerEnabled;
                audio_->SetEqualizerEnabled(settings_.equalizerEnabled);
                InvalidateRect(equalizerEnabledButton_, nullptr, FALSE);
                InvalidateRect(hwnd_, &bottomRect_, FALSE);
                return 0;
            default:
                break;
            }
        }
        if (id >= IDM_PLAY_SELECTED && id <= IDM_SORT_PATH) {
            ExecutePlaylistCommand(id);
            return 0;
        }
        break;
    }

    case WM_HSCROLL:
        if (reinterpret_cast<HWND>(lParam) == volumeSlider_) {
            UpdateVolumeFromSlider();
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
                return 0;
            }
        }
        break;
    }

    case WM_TIMER:
        if (wParam == IDT_UI_TIMER) {
            UpdateProgress();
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

    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(wParam) == playlistBox_) {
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

    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<const NMHDR*>(lParam);
        const bool equalizerSlider = header->idFrom >= IDC_EQUALIZER_SLIDER_BASE &&
            header->idFrom < IDC_EQUALIZER_SLIDER_BASE + MediaEnginePlayer::EqualizerBandCount;
        if ((header->idFrom == IDC_SEEK_SLIDER || header->idFrom == IDC_VOLUME_SLIDER || equalizerSlider) &&
            header->code == NM_CUSTOMDRAW) {
            auto* draw = reinterpret_cast<NMCUSTOMDRAW*>(lParam);
            if (draw->dwDrawStage == CDDS_PREPAINT) {
                return CDRF_NOTIFYPOSTPAINT;
            }
            if (draw->dwDrawStage == CDDS_POSTPAINT) {
                const bool enabled = IsWindowEnabled(header->hwndFrom) != FALSE;
                const HBRUSH background = CreateSolidBrush(ChromeColor);
                FillRect(draw->hdc, &draw->rc, background);
                DeleteObject(background);

                RECT channel{};
                RECT thumbRect{};
                SendMessageW(header->hwndFrom, TBM_GETCHANNELRECT, 0, reinterpret_cast<LPARAM>(&channel));
                SendMessageW(header->hwndFrom, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&thumbRect));
                if (equalizerSlider) {
                    const HBRUSH channelBrush = CreateSolidBrush(RGB(0, 64, 48));
                    FillRect(draw->hdc, &channel, channelBrush);
                    DeleteObject(channelBrush);
                } else {
                    const int centerY = (channel.top + channel.bottom) / 2;
                    RECT track{ channel.left, centerY - ui::Scale(2, dpi_),
                        channel.right, centerY + ui::Scale(2, dpi_) };
                    const HBRUSH trackBrush = CreateSolidBrush(RGB(132, 169, 194));
                    FillRect(draw->hdc, &track, trackBrush);
                    DeleteObject(trackBrush);
                    RECT active = track;
                    active.right = std::clamp((thumbRect.left + thumbRect.right) / 2, track.left, track.right);
                    const HBRUSH activeBrush = CreateSolidBrush(RGB(44, 145, 200));
                    FillRect(draw->hdc, &active, activeBrush);
                    DeleteObject(activeBrush);
                }

                const int thumbWidth = ui::Scale(equalizerSlider ? 8 : 7, dpi_);
                const int thumbHeight = ui::Scale(equalizerSlider ? 8 : 13, dpi_);
                const int centerX = (thumbRect.left + thumbRect.right) / 2;
                const int centerY = (thumbRect.top + thumbRect.bottom) / 2;
                RECT thumb{ centerX - thumbWidth / 2, centerY - thumbHeight / 2,
                    centerX + thumbWidth / 2, centerY + thumbHeight / 2 };
                HRGN shape = CreateRoundRectRgn(thumb.left, thumb.top, thumb.right + 1, thumb.bottom + 1,
                    ui::Scale(3, dpi_), ui::Scale(3, dpi_));
                SelectClipRgn(draw->hdc, shape);
                ui::FillGradient(draw->hdc, thumb, enabled ? RGB(100, 207, 245) : RGB(191, 202, 210),
                    enabled ? RGB(28, 126, 190) : RGB(143, 157, 167), true);
                SelectClipRgn(draw->hdc, nullptr);
                DeleteObject(shape);
                return CDRF_SKIPDEFAULT;
            }
            if (draw->dwDrawStage == CDDS_ITEMPREPAINT && draw->dwItemSpec == TBCD_CHANNEL) {
                if (equalizerSlider) {
                    if (!skin_.DrawBackground(L"eq_slider", draw->hdc, draw->rc)) {
                        const HBRUSH channel = CreateSolidBrush(RGB(0, 64, 48));
                        FillRect(draw->hdc, &draw->rc, channel);
                        DeleteObject(channel);
                    }
                    return CDRF_SKIPDEFAULT;
                }
                RECT thumbRect{};
                SendMessageW(header->hwndFrom, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&thumbRect));
                const int centerY = (draw->rc.top + draw->rc.bottom) / 2;
                RECT track{ draw->rc.left, centerY - ui::Scale(2, dpi_),
                    draw->rc.right, centerY + ui::Scale(2, dpi_) };
                const HBRUSH trackBrush = CreateSolidBrush(RGB(132, 169, 194));
                FillRect(draw->hdc, &track, trackBrush);
                DeleteObject(trackBrush);
                RECT active = track;
                active.right = std::clamp((thumbRect.left + thumbRect.right) / 2, track.left, track.right);
                const wchar_t* fillName = header->idFrom == IDC_SEEK_SLIDER ? L"progress_fill" : L"volume_fill";
                if (!skin_.IsLoaded() || !skin_.DrawBackground(fillName, draw->hdc, active)) {
                    const HBRUSH activeBrush = CreateSolidBrush(RGB(44, 145, 200));
                    FillRect(draw->hdc, &active, activeBrush);
                    DeleteObject(activeBrush);
                }
                return CDRF_SKIPDEFAULT;
            }
            if (draw->dwDrawStage == CDDS_ITEMPREPAINT && draw->dwItemSpec == TBCD_THUMB) {
                const bool enabled = IsWindowEnabled(header->hwndFrom) != FALSE;
                const bool seekThumb = header->idFrom == IDC_SEEK_SLIDER;
                const int thumbWidth = ui::Scale(skin_.IsLoaded() ? (equalizerSlider ? 8 : seekThumb ? 10 : 12) : 7, dpi_);
                const int thumbHeight = ui::Scale(skin_.IsLoaded() ? (equalizerSlider ? 8 : seekThumb ? 10 : 13) : 13, dpi_);
                const int centerX = (draw->rc.left + draw->rc.right) / 2;
                const int centerY = (draw->rc.top + draw->rc.bottom) / 2;
                RECT thumb{ centerX - thumbWidth / 2, centerY - thumbHeight / 2,
                    centerX + thumbWidth / 2, centerY + thumbHeight / 2 };
                if (skin_.IsLoaded()) {
                    const int frame = !enabled ? 3 : (draw->uItemState & CDIS_SELECTED) != 0 ? 2 :
                        (draw->uItemState & CDIS_HOT) != 0 ? 1 : 0;
                    const wchar_t* thumbAsset = equalizerSlider ? L"eq_thumb" : seekThumb ? L"progress_thumb" : L"volume_thumb";
                    const int sourceWidth = equalizerSlider ? 8 : seekThumb ? 10 : 0;
                    if (skin_.DrawFrame(thumbAsset, draw->hdc, thumb, frame, sourceWidth)) {
                        return CDRF_SKIPDEFAULT;
                    }
                }
                HRGN shape = CreateRoundRectRgn(thumb.left, thumb.top, thumb.right + 1, thumb.bottom + 1,
                    ui::Scale(3, dpi_), ui::Scale(3, dpi_));
                SelectClipRgn(draw->hdc, shape);
                ui::FillGradient(draw->hdc, thumb, enabled ? RGB(100, 207, 245) : RGB(191, 202, 210),
                    enabled ? RGB(28, 126, 190) : RGB(143, 157, 167), true);
                SelectClipRgn(draw->hdc, nullptr);
                DeleteObject(shape);
                HPEN border = CreatePen(PS_SOLID, 1, enabled ? RGB(29, 104, 157) : RGB(128, 140, 150));
                HGDIOBJ oldPen = SelectObject(draw->hdc, border);
                HGDIOBJ oldBrush = SelectObject(draw->hdc, GetStockObject(HOLLOW_BRUSH));
                RoundRect(draw->hdc, thumb.left, thumb.top, thumb.right, thumb.bottom,
                    ui::Scale(3, dpi_), ui::Scale(3, dpi_));
                SelectObject(draw->hdc, oldBrush);
                SelectObject(draw->hdc, oldPen);
                DeleteObject(border);
                return CDRF_SKIPDEFAULT;
            }
            return CDRF_DODEFAULT;
        }
        if (header->code == TTN_POP && header->hwndFrom == tooltip_) {
            tooltipPlaylistItem_ = -1;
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
            HWND control = reinterpret_cast<HWND>(info->hdr.idFrom);
            if (control == playlistBox_) {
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
                tooltipText_ = L"添加音乐文件 (Ctrl+O)";
            } else if (control == addFolderButton_) {
                tooltipText_ = L"添加文件夹中的音乐";
            } else if (control == removeButton_) {
                tooltipText_ = L"移除选中音乐 (Delete)";
            } else if (control == clearButton_) {
                tooltipText_ = L"清空播放列表";
            } else if (control == lyricsButton_) {
                tooltipText_ = IsWindowVisible(lyricsWindow_) ? L"隐藏歌词窗口" : L"显示歌词窗口";
            } else if (control == listButton_) {
                tooltipText_ = IsWindowVisible(playlistWindow_) ? L"隐藏播放列表窗口" : L"显示播放列表窗口";
            } else if (control == equalizerButton_) {
                tooltipText_ = IsWindowVisible(equalizerWindow_) ? L"隐藏均衡器窗口" : L"显示均衡器窗口";
            } else if (control == previousButton_) {
                tooltipText_ = L"上一曲 (Ctrl+←)";
            } else if (control == playButton_) {
                tooltipText_ = audio_ && audio_->IsPlaying() ? L"暂停 (Space)" :
                    audio_ && audio_->IsPaused() ? L"继续播放 (Space)" : L"播放 (Space)";
            } else if (control == stopButton_) {
                tooltipText_ = L"停止播放";
            } else if (control == nextButton_) {
                tooltipText_ = L"下一曲 (Ctrl+→)";
            } else if (control == muteButton_) {
                tooltipText_ = settings_.isMuted ? L"取消静音" : L"静音";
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
        DestroyWindow(hwnd_);
        return 0;

    case WM_DESTROY:
        closing_ = true;
        RemoveTrayIcon();
        KillTimer(hwnd_, IDT_UI_TIMER);
        DragAcceptFiles(hwnd_, FALSE);
        if (audio_) {
            audio_->Shutdown();
        }
        SaveSettings();
        DestroyPanelWindows();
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
        const UINT titleIds[] = { IDC_MINIMIZE_BUTTON, IDC_CLOSE_BUTTON };
        for (UINT id : titleIds) {
            TOOLINFOW titleTool{ sizeof(titleTool) };
            titleTool.uFlags = TTF_SUBCLASS;
            titleTool.hwnd = hwnd_;
            titleTool.uId = id;
            titleTool.lpszText = LPSTR_TEXTCALLBACKW;
            SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&titleTool));
        }
        SendMessageW(tooltip_, TTM_SETMAXTIPWIDTH, 0, ui::Scale(600, dpi_));
    }

    DragAcceptFiles(hwnd_, TRUE);
    SetTimer(hwnd_, IDT_UI_TIMER, 50, nullptr);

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

    Layout();
    UpdateTransportState();
    return true;
}

void MainWindow::RecreateFonts() {
    DeleteFonts();
    normalFont_ = ui::CreateUiFont(dpi_, 9, FW_NORMAL);
    boldFont_ = ui::CreateUiFont(dpi_, 9, FW_SEMIBOLD);
    titleFont_ = ui::CreateUiFont(dpi_, 10, FW_SEMIBOLD);
    timeFont_ = ui::CreateUiFont(dpi_, 22, FW_NORMAL, true);
    lyricFont_ = ui::CreateUiFont(dpi_, 16, FW_SEMIBOLD);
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
        SendMessageW(equalizerPresetCombo_, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), ui::Scale(13, dpi_));
        SendMessageW(equalizerPresetCombo_, CB_SETITEMHEIGHT, 0, ui::Scale(17, dpi_));
    }
}

void MainWindow::DeleteFonts() {
    HFONT* fonts[] = { &normalFont_, &boldFont_, &titleFont_, &timeFont_, &lyricFont_, &smallFont_, &monoFont_ };
    for (HFONT* font : fonts) {
        if (*font != nullptr) {
            DeleteObject(*font);
            *font = nullptr;
        }
    }
}

void MainWindow::ShowLogoMenu() {
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }
    AppendMenuW(menu, MF_STRING, IDC_ADD_FILES_BUTTON, L"添加音乐文件...\tCtrl+O");
    AppendMenuW(menu, MF_STRING, IDC_ADD_FOLDER_BUTTON, L"添加文件夹...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (IsWindowVisible(lyricsWindow_) ? MF_CHECKED : MF_UNCHECKED),
        IDC_LYRICS_BUTTON, L"歌词窗口");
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
    AppendMenuW(menu, MF_STRING, IDM_ASSOCIATE_MEDIA, L"关联音视频图标和打开方式...");
    AppendMenuW(menu, MF_STRING, IDM_ABOUT_PLAYER, L"关于播放器");
    AppendMenuW(menu, MF_STRING, IDC_CLOSE_BUTTON, L"退出播放器");

    RECT windowRect{};
    GetWindowRect(hwnd_, &windowRect);
    const int iconX = skin_.IsLoaded() ? 6 : 8;
    const int menuX = windowRect.left + ui::Scale(iconX, dpi_);
    const int menuY = windowRect.top + titleRect_.bottom;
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

void MainWindow::ToggleMiniMode() {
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
        HMONITOR monitor = MonitorFromRect(&current, MONITOR_DEFAULTTONEAREST);
        MONITORINFO monitorInfo{ sizeof(monitorInfo) };
        RECT workArea{};
        if (!GetMonitorInfoW(monitor, &monitorInfo)) {
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
        } else {
            workArea = monitorInfo.rcWork;
        }
        const int width = std::min(ui::Scale(200, dpi_), Width(workArea));
        const int height = std::min(ui::Scale(25, dpi_), Height(workArea));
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
        RECT restored = normalWindowRect_;
        if (!hasNormalWindowRect_) {
            GetWindowRect(hwnd_, &restored);
        }
        restored.right = restored.left + ui::Scale(270, dpi_);
        restored.bottom = restored.top + ui::Scale(168, dpi_);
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
}

void MainWindow::UpdateSpectrum() {
    std::array<float, MediaEnginePlayer::SpectrumBandCount> target{};
    if (audio_ && audio_->IsLoaded()) {
        target = audio_->GetSpectrum();
    }
    for (std::size_t band = 0; band < spectrum_.size(); ++band) {
        const float value = std::isfinite(target[band]) ? std::clamp(target[band], 0.0f, 1.0f) : 0.0f;
        const float smoothing = value > spectrum_[band] ? 0.34f : 0.16f;
        spectrum_[band] += (value - spectrum_[band]) * smoothing;
        if (std::fabs(value - spectrum_[band]) < 0.002f) {
            spectrum_[band] = value;
        }
    }
    if (!miniMode_) {
        InvalidateRect(hwnd_, &screenRect_, FALSE);
    } else {
        RECT visual{ ui::Scale(133, dpi_), ui::Scale(2, dpi_), ui::Scale(173, dpi_), ui::Scale(23, dpi_) };
        InvalidateRect(hwnd_, &visual, FALSE);
    }
}

void MainWindow::LayoutSkin() {
    RECT client{};
    GetClientRect(hwnd_, &client);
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

    if (miniMode_) {
        titleRect_ = { 0, 0, client.right, client.bottom };
        screenRect_ = {};
        bottomRect_ = {};
        place(logoButton_, 0, 0, 0, 0, false);
        place(addFilesButton_, 0, 0, 0, 0, false);
        place(addFolderButton_, 0, 0, 0, 0, false);
        place(listButton_, 0, 0, 0, 0, false);
        place(equalizerButton_, 0, 0, 0, 0, false);
        place(seekSlider_, 0, 0, 0, 0, false);
        place(volumeSlider_, 0, 0, 0, 0, false);
        place(playButton_, 26, 3, 45, 23);
        place(stopButton_, 48, 5, 64, 21);
        place(previousButton_, 70, 5, 86, 21);
        place(nextButton_, 89, 5, 105, 21);
        place(muteButton_, 111, 5, 127, 21);
        minimizeIconRect_ = rect(174, 1, 186, 11);
        closeIconRect_ = rect(186, 1, 198, 11);
        place(minimizeButton_, 0, 0, 0, 0, false);
        place(miniButton_, 174, 12, 186, 22);
        place(closeButton_, 0, 0, 0, 0, false);
        place(lyricsButton_, 186, 12, 198, 22);
    } else {
        titleRect_ = { 0, 0, client.right, ui::Scale(24, dpi_) };
        screenRect_ = rect(7, 27, 263, 110);
        bottomRect_ = { 0, ui::Scale(110, dpi_), client.right, client.bottom };
        place(logoButton_, 0, 0, 0, 0, false);
        place(addFolderButton_, 131, 4, 148, 23);
        place(lyricsButton_, 150, 4, 167, 23);
        place(equalizerButton_, 169, 4, 186, 23);
        place(listButton_, 188, 4, 205, 23);
        minimizeIconRect_ = rect(212, 4, 229, 23);
        closeIconRect_ = rect(248, 4, 265, 23);
        place(minimizeButton_, 0, 0, 0, 0, false);
        place(miniButton_, 230, 4, 247, 23);
        place(closeButton_, 0, 0, 0, 0, false);
        place(seekSlider_, 5, 112, 265, 122);
        place(playButton_, 10, 130, 40, 160);
        place(stopButton_, 43, 134, 65, 156);
        place(previousButton_, 75, 134, 97, 156);
        place(nextButton_, 100, 134, 122, 156);
        place(muteButton_, 132, 134, 154, 156);
        place(volumeSlider_, 160, 137, 258, 150);
        place(addFilesButton_, 0, 0, 0, 0, false);
    }
    if (tooltip_ != nullptr) {
        const UINT ids[] = { IDC_MINIMIZE_BUTTON, IDC_CLOSE_BUTTON };
        const RECT rects[] = { minimizeIconRect_, closeIconRect_ };
        for (int index = 0; index < 2; ++index) {
            TOOLINFOW tool{ sizeof(tool) };
            tool.uFlags = TTF_SUBCLASS;
            tool.hwnd = hwnd_;
            tool.uId = ids[index];
            tool.rect = rects[index];
            tool.lpszText = LPSTR_TEXTCALLBACKW;
            SendMessageW(tooltip_, TTM_SETTOOLINFOW, 0, reinterpret_cast<LPARAM>(&tool));
        }
    }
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
    RECT info = rect(10, 32, 260, 46);
    const AudioTrack* currentTrack = playlist_.CurrentTrack();
    const std::wstring title = currentTrack ? currentTrack->DisplayName() : std::wstring(AppTitle);
    ui::DrawText(dc, title, normalFont_, info, RGB(255, 255, 255),
        DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

    RECT visual = rect(8, 52, 168, 108);
    const HBRUSH black = CreateSolidBrush(RGB(0, 0, 0));
    const HBRUSH empty = CreateSolidBrush(RGB(0, 38, 70));
    const HBRUSH peak = CreateSolidBrush(RGB(255, 255, 255));
    FillRect(dc, &visual, black);
    constexpr std::size_t bands = 18;
    for (std::size_t band = 0; band < bands; ++band) {
        const std::size_t begin = band * spectrum_.size() / bands;
        const std::size_t end = (band + 1) * spectrum_.size() / bands;
        float value = 0.0f;
        for (std::size_t source = begin; source < end; ++source) {
            value = std::max(value, spectrum_[source]);
        }
        RECT bar{ visual.left + static_cast<int>(band) * Width(visual) / static_cast<int>(bands), visual.top,
            visual.left + static_cast<int>(band + 1) * Width(visual) / static_cast<int>(bands) - ui::Scale(1, dpi_),
            visual.bottom };
        FillRect(dc, &bar, empty);
        const int activeHeight = std::clamp(static_cast<int>(std::lround(value * Height(bar))), 0, Height(bar));
        if (activeHeight > 0) {
            RECT active{ bar.left, bar.bottom - activeHeight, bar.right, bar.bottom };
            ui::FillGradient(dc, active, RGB(255, 0, 128), RGB(0, 128, 255), true);
            RECT cap{ active.left, active.top, active.right, std::min(active.bottom, active.top + ui::Scale(1, dpi_)) };
            FillRect(dc, &cap, peak);
        }
    }
    DeleteObject(peak);
    DeleteObject(empty);
    DeleteObject(black);

    const std::wstring time = ui::FormatTime(positionSeconds_);
    const int digitWidth = ui::Scale(10, dpi_);
    const int colonWidth = ui::Scale(6, dpi_);
    int x = ui::Scale(258, dpi_) - digitWidth * 4 - colonWidth;
    const HBRUSH colonBrush = CreateSolidBrush(RGB(0, 196, 128));
    for (const wchar_t character : time) {
        if (character >= L'0' && character <= L'9') {
            RECT digit{ x, ui::Scale(57, dpi_), x + digitWidth, ui::Scale(70, dpi_) };
            skin_.DrawFrame(L"number", dc, digit, character - L'0', 12);
            x += digitWidth;
        } else {
            RECT upper{ x + ui::Scale(2, dpi_), ui::Scale(61, dpi_),
                x + ui::Scale(4, dpi_), ui::Scale(63, dpi_) };
            RECT lower{ upper.left, ui::Scale(66, dpi_), upper.right, ui::Scale(68, dpi_) };
            FillRect(dc, &upper, colonBrush);
            FillRect(dc, &lower, colonBrush);
            x += colonWidth;
        }
    }
    DeleteObject(colonBrush);

    RECT stereo = rect(208, 76, 258, 88);
    ui::DrawText(dc, L"立体声", smallFont_, stereo, RGB(0, 196, 128),
        DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
    RECT status = rect(180, 94, 258, 106);
    const wchar_t* state = audio_ && audio_->IsPlaying() ? L"播放" : audio_ && audio_->IsPaused() ? L"暂停" : L"就绪";
    ui::DrawText(dc, state, smallFont_, status, RGB(0, 196, 128),
        DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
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
        RECT brand{ titleRect_.left + ui::Scale(32, dpi_), textY,
            titleRect_.left + ui::Scale(127, dpi_), textY + textSize.cy };
        ui::DrawText(dc, L"开锁哥", boldFont_, brand, RGB(220, 237, 249),
            DT_LEFT | DT_SINGLELINE | DT_TOP | DT_END_ELLIPSIS);
    }
    DrawFunctionIcon(dc, minimizeIconRect_, IDC_MINIMIZE_BUTTON, TitleIconColor);
    DrawFunctionIcon(dc, closeIconRect_, IDC_CLOSE_BUTTON, TitleIconColor);
    if (miniMode_ && !usingSkin && Width(titleRect_) >= ui::Scale(400, dpi_)) {
        RECT titleText{ titleRect_.left + ui::Scale(170, dpi_), titleRect_.top,
            titleRect_.right - ui::Scale(132, dpi_), titleRect_.bottom };
        const std::wstring titleContent = playlist_.CurrentTrack()
            ? playlist_.CurrentTrack()->DisplayName() : AppTitle;
        ui::DrawText(dc, titleContent, smallFont_, titleText, RGB(232, 245, 255),
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }

    if (miniMode_) {
        RECT visual{ ui::Scale(133, dpi_), ui::Scale(2, dpi_), ui::Scale(173, dpi_), ui::Scale(23, dpi_) };
        const HBRUSH background = CreateSolidBrush(usingSkin ? RGB(0, 0, 0) : ChromeColor);
        FillRect(dc, &visual, background);
        DeleteObject(background);
        const HBRUSH bars = CreateSolidBrush(usingSkin ? RGB(0, 196, 128) : RGB(44, 181, 222));
        for (int band = 0; band < 10; ++band) {
            const int barHeight = std::clamp(static_cast<int>(spectrum_[band * 2] * Height(visual)), 1, Height(visual));
            RECT bar{ visual.left + band * 4, visual.bottom - barHeight,
                visual.left + band * 4 + 2, visual.bottom };
            FillRect(dc, &bar, bars);
        }
        DeleteObject(bars);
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
    const HBRUSH activeBrush = CreateSolidBrush(RGB(40, 178, 218));
    const HBRUSH capBrush = CreateSolidBrush(usingSkin ? RGB(255, 255, 255) : RGB(137, 238, 255));
    constexpr std::size_t displayedBands = 18;
    for (std::size_t band = 0; band < displayedBands; ++band) {
        const std::size_t sourceStart = band * spectrum_.size() / displayedBands;
        const std::size_t sourceEnd = (band + 1) * spectrum_.size() / displayedBands;
        float value = 0.0f;
        for (std::size_t source = sourceStart; source < sourceEnd; ++source) {
            value = std::max(value, spectrum_[source]);
        }
        RECT bar{ spectrumRect.left + static_cast<int>(band) * Width(spectrumRect) /
                static_cast<int>(displayedBands), spectrumRect.top,
            spectrumRect.left + static_cast<int>(band + 1) * Width(spectrumRect) /
                static_cast<int>(displayedBands) - ui::Scale(1, dpi_), spectrumRect.bottom };
        if (bar.right <= bar.left) {
            continue;
        }
        const int activeHeight = std::clamp(static_cast<int>(std::lround(value * Height(bar))),
            0, Height(bar));
        if (activeHeight > 0) {
            RECT active{ bar.left, bar.bottom - activeHeight, bar.right, bar.bottom };
            if (usingSkin) {
                ui::FillGradient(dc, active, RGB(255, 0, 128), RGB(0, 128, 255), true);
            } else {
                FillRect(dc, &active, activeBrush);
            }
            RECT cap{ active.left, active.top, active.right,
                std::min(active.bottom, active.top + ui::Scale(1, dpi_)) };
            FillRect(dc, &cap, capBrush);
        }
    }
    DeleteObject(capBrush);
    DeleteObject(activeBrush);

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
            line(11, 5, 15, 11);
            line(15, 5, 11, 11);
        } else {
            line(11, 5, 13, 7);
            line(13, 7, 13, 9);
            line(13, 9, 11, 11);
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

    if (skin_.IsLoaded() && item.CtlID != IDC_LOGO_BUTTON) {
        const wchar_t* asset = nullptr;
        const bool playing = audio_ && audio_->IsPlaying();
        if (miniMode_) {
            switch (item.CtlID) {
            case IDC_PLAY_BUTTON: asset = playing ? L"mini_pause" : L"mini_play"; break;
            case IDC_STOP_BUTTON: asset = L"mini_stop"; break;
            case IDC_PREVIOUS_BUTTON: asset = L"mini_prev"; break;
            case IDC_NEXT_BUTTON: asset = L"mini_next"; break;
            case IDC_MUTE_BUTTON: asset = L"mini_mute"; break;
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
            case IDC_MUTE_BUTTON: asset = L"mute"; break;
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
        if (asset != nullptr) {
            const int frame = disabled ? 3 : pressed ? 2 : hot ? 1 : 0;
            if (skin_.DrawFrame(asset, item.hDC, item.rcItem, frame)) {
                return;
            }
        }
    }

    if (skin_.IsLoaded() && (item.CtlID == IDC_EQUALIZER_ENABLED || item.CtlID == IDC_EQUALIZER_RESET)) {
        const bool enabledButton = item.CtlID == IDC_EQUALIZER_ENABLED;
        int frame = disabled ? 3 : pressed ? 2 : hot ? 1 : 0;
        if (enabledButton && settings_.equalizerEnabled) {
            frame = 2;
        }
        if (skin_.DrawFrame(enabledButton ? L"eq_enabled" : L"eq_reset", item.hDC, item.rcItem, frame)) {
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
        const HBRUSH checkBrush = CreateSolidBrush(settings_.equalizerEnabled ? RGB(40, 178, 218) : RGB(8, 30, 48));
        FillRect(item.hDC, &check, checkBrush);
        DeleteObject(checkBrush);
        HPEN checkPen = CreatePen(PS_SOLID, 1, RGB(102, 174, 208));
        const HGDIOBJ oldPen = SelectObject(item.hDC, checkPen);
        const HGDIOBJ oldBrush = SelectObject(item.hDC, GetStockObject(HOLLOW_BRUSH));
        Rectangle(item.hDC, check.left, check.top, check.right, check.bottom);
        SelectObject(item.hDC, oldBrush);
        SelectObject(item.hDC, oldPen);
        DeleteObject(checkPen);
        if (settings_.equalizerEnabled) {
            ui::DrawText(item.hDC, L"✓", smallFont_, check, RGB(240, 253, 255),
                DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        }
        RECT label{ check.right + ui::Scale(7, dpi_), item.rcItem.top,
            item.rcItem.right - ui::Scale(4, dpi_), item.rcItem.bottom };
        ui::DrawText(item.hDC, text, normalFont_, label, RGB(220, 239, 250),
            DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        return;
    }

    COLORREF foreground = titleButton ? TitleIconColor : RGB(102, 220, 255);
    if (titleButton && item.CtlID == IDC_PIN_BUTTON && settings_.alwaysOnTop) {
        foreground = RGB(126, 231, 255);
    }
    if (disabled) {
        foreground = RGB(112, 137, 153);
    }

    const bool transportButton = item.CtlID == IDC_PREVIOUS_BUTTON || item.CtlID == IDC_PLAY_BUTTON ||
        item.CtlID == IDC_STOP_BUTTON || item.CtlID == IDC_NEXT_BUTTON;
    const HBRUSH transparentBackground = CreateSolidBrush(ChromeColor);
    FillRect(item.hDC, &item.rcItem, transparentBackground);
    DeleteObject(transparentBackground);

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
        HFONT font = item.CtlID == IDC_PLAY_BUTTON ? boldFont_ : normalFont_;
        ui::DrawText(item.hDC, text, font, textRect, foreground,
            DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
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
        background = selected ? RGB(50, 105, 200) : item.itemID % 2 == 0 ? RGB(0, 0, 0) : RGB(32, 32, 32);
        foreground = current ? RGB(0, 255, 0) : selected ? RGB(255, 255, 255) : RGB(0, 128, 255);
        secondary = RGB(192, 128, 32);
    }
    const HBRUSH brush = CreateSolidBrush(background);
    FillRect(item.hDC, &item.rcItem, brush);
    DeleteObject(brush);

    RECT textRect = item.rcItem;
    if (current) {
        RECT accent = item.rcItem;
        accent.right = accent.left + ui::Scale(3, dpi_);
        const HBRUSH accentBrush = CreateSolidBrush(selected ? RGB(130, 226, 255) : RGB(30, 145, 207));
        FillRect(item.hDC, &accent, accentBrush);
        DeleteObject(accentBrush);
    }

    RECT number{ item.rcItem.left + ui::Scale(8, dpi_), item.rcItem.top,
        item.rcItem.left + ui::Scale(28, dpi_), item.rcItem.bottom };
    wchar_t indexText[16];
    swprintf_s(indexText, L"%u", item.itemID + 1);
    ui::DrawText(item.hDC, indexText, monoFont_, number, secondary, DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    RECT name{ item.rcItem.left + ui::Scale(32, dpi_), item.rcItem.top,
        item.rcItem.right - ui::Scale(62, dpi_), item.rcItem.bottom };
    ui::DrawText(item.hDC, track->DisplayName(), normalFont_, name, foreground);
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
    RECT duration{ item.rcItem.right - ui::Scale(58, dpi_), item.rcItem.top,
        item.rcItem.right - ui::Scale(6, dpi_), item.rcItem.bottom };
    ui::DrawText(item.hDC, durationText, monoFont_, duration, secondary, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);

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
    const auto oldSelection = SelectedIds();
    SendMessageW(playlistBox_, WM_SETREDRAW, FALSE, 0);
    SendMessageW(playlistBox_, LB_RESETCONTENT, 0, 0);
    for (const AudioTrack& track : playlist_.Tracks()) {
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
    if (selectCurrent && playlist_.CurrentTrack()) {
        const int index = playlist_.CurrentIndex();
        if (index >= 0) {
            SendMessageW(playlistBox_, LB_SETTOPINDEX, std::max(0, index - 3), 0);
        }
    }
    InvalidateRect(playlistBox_, nullptr, TRUE);
    UpdatePlaylistWindowTitle();
    UpdateTransportState();
}

void MainWindow::UpdateTrackDurations() {
    for (const AudioTrack& track : playlist_.Tracks()) {
        if (track.metadataLoaded) {
            continue;
        }
        const auto cached = metadataCache_.find(track.filePath);
        MediaMetadata metadata;
        if (cached != metadataCache_.end()) {
            metadata = cached->second;
        } else {
            metadata = MediaEnginePlayer::QueryMetadata(track.filePath);
            metadataCache_[track.filePath] = metadata;
        }
        playlist_.SetTrackMetadata(track.id, metadata.title, metadata.artist,
            metadata.album, metadata.durationSeconds);
    }
}

void MainWindow::LoadLyrics(const AudioTrack* track) {
    lyrics_ = track ? LrcReader::LoadForTrack(track->filePath) : std::vector<LrcLine>{};
    lastLyricIndex_ = -2;
    UpdateLyrics(0.0);
}

void MainWindow::UpdateLyrics(double position) {
    if (lyrics_.empty()) {
        if (lastLyricIndex_ != -1) {
            previousLyric_.clear();
            currentLyric_ = playlist_.CurrentTrack() ? L"未找到同名 LRC 歌词" : L"添加本地音乐，开始聆听";
            nextLyric_ = playlist_.CurrentTrack() ? L"将歌词文件与音乐放在同一目录即可显示" : L"支持 MP3 / WAV / FLAC / WMA / M4A / AAC";
            lastLyricIndex_ = -1;
            InvalidateRect(hwnd_, &screenRect_, FALSE);
            if (lyricsWindow_ != nullptr) {
                InvalidateRect(lyricsWindow_, nullptr, FALSE);
            }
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
    durationSeconds_ = audio_->Duration();
    if (!seeking_) {
        positionSeconds_ = std::clamp(audio_->CurrentTime(), 0.0, durationSeconds_ > 0.0 ? durationSeconds_ : 0.0);
        if (durationSeconds_ > 0.0) {
            const int value = static_cast<int>(std::lround(positionSeconds_ / durationSeconds_ * SeekRange));
            SendMessageW(seekSlider_, TBM_SETPOS, TRUE, std::clamp(value, 0, SeekRange));
        }
        UpdateLyrics(positionSeconds_);
    }
    EnableWindow(seekSlider_, durationSeconds_ > 0.0);
    InvalidateRect(hwnd_, &screenRect_, FALSE);
    InvalidateRect(hwnd_, &bottomRect_, FALSE);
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
    statusText_ = L"正在播放：" + track.DisplayName();
    UpdateTransportState();
}

void MainWindow::TogglePlayback() {
    if (!audio_) {
        return;
    }
    if (audio_->IsPlaying()) {
        audio_->Pause();
        statusText_ = L"播放已暂停";
        UpdateTransportState();
        return;
    }
    if (audio_->IsPaused()) {
        audio_->Resume();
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
    const int answer = MessageBoxW(hwnd_,
        L"将把常见音视频文件关联到开锁哥，使用新 logo 作为文件图标，并将开锁哥设为打开程序。是否继续？",
        AppTitle, MB_YESNO | MB_ICONQUESTION);
    if (answer != IDYES) {
        return;
    }

    wchar_t modulePath[MAX_PATH]{};
    const DWORD pathLength = GetModuleFileNameW(nullptr, modulePath, MAX_PATH);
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
    MessageBoxW(hwnd_, success ?
        L"音视频关联已写入并刷新图标。若 Windows 已保留其他默认应用，请在系统“默认应用”设置中选择开锁哥。" :
        L"部分文件关联未能写入，请检查当前用户权限后重试。",
        AppTitle, MB_OK | (success ? MB_ICONINFORMATION : MB_ICONWARNING));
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
    playlist_.SortByName();
    RefreshPlaylist(true);
    InvalidateRect(hwnd_, &bottomRect_, FALSE);
}

void MainWindow::SortByPath() {
    playlist_.SortByPath();
    RefreshPlaylist(true);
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
    AppendMenuW(menu, MF_STRING, IDM_PLAY_SELECTED, L"播放选中");
    AppendMenuW(menu, MF_STRING, IDM_REMOVE_SELECTED, L"移除选中");
    AppendMenuW(menu, MF_STRING, IDM_CLEAR_LIST, L"清空列表");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_SORT_NAME, L"按文件名排序");
    AppendMenuW(menu, MF_STRING, IDM_SORT_PATH, L"按完整路径排序");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_NEW_PLAYLIST, L"新建播放列表");
    const bool selected = !SelectedIds().empty();
    EnableMenuItem(menu, IDM_PLAY_SELECTED, MF_BYCOMMAND | (selected ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, IDM_REMOVE_SELECTED, MF_BYCOMMAND | (selected ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, IDM_CLEAR_LIST, MF_BYCOMMAND | (playlist_.Tracks().empty() ? MF_GRAYED : MF_ENABLED));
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
    if (item < 0) {
        SendMessageW(tooltip_, TTM_POP, 0, 0);
        return;
    }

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
    const RECT itemScreen{ topLeft.x, topLeft.y, bottomRight.x, bottomRight.y };
    RECT tip{};
    GetWindowRect(tooltip_, &tip);
    const int tipWidth = Width(tip);
    const int tipHeight = Height(tip);
    HMONITOR monitor = MonitorFromRect(&itemScreen, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo{ sizeof(monitorInfo) };
    RECT workArea{};
    if (GetMonitorInfoW(monitor, &monitorInfo)) {
        workArea = monitorInfo.rcWork;
    } else {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    }
    const int x = std::clamp(itemScreen.left + (Width(itemScreen) - tipWidth) / 2,
        workArea.left, std::max(workArea.left, workArea.right - tipWidth));
    const int y = std::clamp(itemScreen.bottom + ui::Scale(4, dpi_),
        workArea.top, std::max(workArea.top, workArea.bottom - tipHeight));
    SendMessageW(tooltip_, TTM_TRACKPOSITION, 0, MAKELPARAM(x, y));
}

void MainWindow::ExecutePlaylistCommand(int command) {
    switch (command) {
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
    case IDM_CLEAR_LIST: ClearPlaylist(); break;
    case IDM_SORT_NAME: SortByName(); break;
    case IDM_SORT_PATH: SortByPath(); break;
    case IDM_NEW_PLAYLIST: CreatePlaylist(); break;
    default: break;
    }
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
    audio_->SetVolume(settings_.volume);
    audio_->SetMuted(settings_.isMuted);
    SetWindowTextW(muteButton_, settings_.isMuted ? L"∅" : L"♪");
    InvalidateRect(hwnd_, &bottomRect_, FALSE);
}

void MainWindow::ShowError(const std::wstring& message) {
    if (!closing_) {
        MessageBoxW(hwnd_, message.c_str(), AppTitle, MB_OK | MB_ICONERROR);
    }
}

} // namespace lockking
