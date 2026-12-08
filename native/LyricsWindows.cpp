#define NOMINMAX
#include "LyricsWindows.h"

#include <algorithm>
#include <windowsx.h>

#include "Ui.h"

namespace lockking {

namespace {

int SystemDpi() {
    HDC screen = GetDC(nullptr);
    int dpi = 96;
    if (screen != nullptr) {
        dpi = GetDeviceCaps(screen, LOGPIXELSY);
        ReleaseDC(nullptr, screen);
    }
    return dpi;
}

} // namespace

// ===========================================================================
// DesktopLyricsWindow
// ===========================================================================

DesktopLyricsWindow::~DesktopLyricsWindow() {
    Destroy();
}

bool DesktopLyricsWindow::Create(HINSTANCE instance, const DesktopLyricsSettings& settings,
    CloseCallback onClose) {
    instance_ = instance;
    onClose_ = std::move(onClose);
    fontSize_ = settings.fontSize;
    color_ = settings.color;
    locked_ = settings.locked;

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"LockKingDesktopLyrics";
    RegisterClassExW(&wc);

    DWORD exStyle = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE;
    if (locked_) {
        exStyle |= WS_EX_TRANSPARENT;
    }
    hwnd_ = CreateWindowExW(exStyle, L"LockKingDesktopLyrics", L"", WS_POPUP,
        settings.x, settings.y, std::max(80, settings.width), 50, nullptr, nullptr, instance, this);
    if (hwnd_ == nullptr) {
        return false;
    }
    font_ = Font();
    UpdateSize();
    Paint();
    if (settings.visible) {
        Show();
    }
    return true;
}

void DesktopLyricsWindow::Destroy() {
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (font_ != nullptr) {
        DeleteObject(font_);
        font_ = nullptr;
    }
}

bool DesktopLyricsWindow::IsVisible() const {
    return hwnd_ != nullptr && IsWindowVisible(hwnd_) != FALSE;
}

void DesktopLyricsWindow::Show() {
    if (hwnd_ == nullptr) {
        return;
    }
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void DesktopLyricsWindow::Hide() {
    if (hwnd_ != nullptr) {
        ShowWindow(hwnd_, SW_HIDE);
    }
}

void DesktopLyricsWindow::SetLyrics(const std::wstring& text) {
    text_ = text.empty() ? L"暂无歌词" : text;
    UpdateSize();
    Paint();
}

void DesktopLyricsWindow::SetLocked(bool locked) {
    locked_ = locked;
    ApplyExStyle();
    Paint();
}

void DesktopLyricsWindow::SetFontSize(int size) {
    fontSize_ = std::clamp(size, 12, 72);
    font_ = Font();
    UpdateSize();
    Paint();
}

void DesktopLyricsWindow::SetColor(COLORREF color) {
    color_ = color;
    Paint();
}

void DesktopLyricsWindow::SetGradientColors(COLORREF c2, COLORREF c3) {
    color2_ = c2;
    color3_ = c3;
    Paint();
}

void DesktopLyricsWindow::SetAutoFit(bool autoFit) {
    autoFit_ = autoFit;
    UpdateSize();
    Paint();
}

void DesktopLyricsWindow::SaveSettings(DesktopLyricsSettings& settings) const {
    settings.locked = locked_;
    settings.fontSize = fontSize_;
    settings.color = color_;
    settings.visible = IsVisible();
    if (hwnd_ != nullptr) {
        RECT rect{};
        if (GetWindowRect(hwnd_, &rect)) {
            settings.x = rect.left;
            settings.y = rect.top;
            settings.width = rect.right - rect.left;
        }
    }
}

DesktopLyricsWindow* DesktopLyricsWindow::Self(HWND hwnd) const {
    return reinterpret_cast<DesktopLyricsWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

int DesktopLyricsWindow::Dpi() const {
    return SystemDpi();
}

HFONT DesktopLyricsWindow::Font() {
    if (font_ != nullptr) {
        DeleteObject(font_);
        font_ = nullptr;
    }
    // 使用灰度抗锯齿字体，避免 ClearType 彩色次像素在透明背景上产生彩色描边。
    const int height = -MulDiv(fontSize_, Dpi(), 72);
    return CreateFontW(height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
}

void DesktopLyricsWindow::ApplyExStyle() {
    if (hwnd_ == nullptr) {
        return;
    }
    LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    if (locked_) {
        ex |= WS_EX_TRANSPARENT;
    } else {
        ex &= ~WS_EX_TRANSPARENT;
    }
    SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex);
}

void DesktopLyricsWindow::UpdateSize() {
    if (!autoFit_ || hwnd_ == nullptr || font_ == nullptr) {
        return;
    }
    HDC dc = GetDC(hwnd_);
    if (dc == nullptr) {
        return;
    }
    HGDIOBJ oldFont = SelectObject(dc, font_);
    SIZE size{};
    GetTextExtentPoint32W(dc, text_.c_str(), static_cast<int>(text_.size()), &size);
    SelectObject(dc, oldFont);
    ReleaseDC(hwnd_, dc);

    int wantW = size.cx + 32; // 左右留白 + 关闭按钮
    int wantH = size.cy + 10;
    RECT rect{};
    GetWindowRect(hwnd_, &rect);
    const int centerX = rect.left + (rect.right - rect.left) / 2;
    int x = centerX - wantW / 2;
    int y = rect.top;

    HMONITOR monitor = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{ sizeof(info) };
    if (GetMonitorInfoW(monitor, &info)) {
        const int workW = info.rcWork.right - info.rcWork.left;
        const int workH = info.rcWork.bottom - info.rcWork.top;
        wantW = std::clamp(wantW, 80, workW);
        wantH = std::clamp(wantH, 24, workH);
        // 宽度变化时保持歌词中心不动，避免整句歌词只向右扩展。
        x = centerX - wantW / 2;
        const int minX = static_cast<int>(info.rcWork.left);
        const int maxX = static_cast<int>(std::max(info.rcWork.left, info.rcWork.right - wantW));
        const int minY = static_cast<int>(info.rcWork.top);
        const int maxY = static_cast<int>(std::max(info.rcWork.top, info.rcWork.bottom - wantH));
        x = std::clamp(x, minX, maxX);
        y = std::clamp(y, minY, maxY);
    }
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, wantW, wantH, SWP_NOACTIVATE);
}

void DesktopLyricsWindow::Paint() {
    if (hwnd_ == nullptr) {
        return;
    }
    RECT client{};
    GetClientRect(hwnd_, &client);
    const int width = client.right;
    const int height = client.bottom;
    if (width <= 0 || height <= 0) {
        return;
    }

    // 32bpp 顶朝下 DIB：先用白色在黑色背景上绘制文字与关闭标记，得到灰度覆盖率，
    // 再转换为“颜色 + 预乘 alpha”，用 UpdateLayeredWindow 输出，彻底消除色键描边。
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC screen = GetDC(nullptr);
    if (screen == nullptr) {
        return;
    }
    HDC dc = CreateCompatibleDC(screen);
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dc == nullptr || dib == nullptr || bits == nullptr) {
        if (dib != nullptr) {
            DeleteObject(dib);
        }
        if (dc != nullptr) {
            DeleteDC(dc);
        }
        ReleaseDC(nullptr, screen);
        return;
    }
    const HGDIOBJ oldBitmap = SelectObject(dc, dib);
    ZeroMemory(bits, static_cast<size_t>(width) * static_cast<size_t>(height) * 4);

    SetBkMode(dc, TRANSPARENT);
    if (font_ != nullptr) {
        RECT textRect{ 0, 0, width, height };
        textRect.right -= locked_ ? 8 : 24;
        SetTextColor(dc, RGB(255, 255, 255));
        const HGDIOBJ oldFont = SelectObject(dc, font_);
        DrawTextW(dc, text_.c_str(), static_cast<int>(text_.size()), &textRect,
            DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        SelectObject(dc, oldFont);
    }
    if (!locked_) {
        const HPEN pen = CreatePen(PS_SOLID, 1, RGB(200, 200, 200));
        const HGDIOBJ oldPen = SelectObject(dc, pen);
        const int x0 = width - 15;
        const int x1 = width - 5;
        MoveToEx(dc, x0, 4, nullptr);
        LineTo(dc, x1, 14);
        MoveToEx(dc, x1, 4, nullptr);
        LineTo(dc, x0, 14);
        SelectObject(dc, oldPen);
        DeleteObject(pen);
    }

    // 先解选位图，确保 GDI 绘制已写入 DIB，再处理像素。
    SelectObject(dc, oldBitmap);

    auto* pixels = static_cast<BYTE*>(bits);
    const float denominator = static_cast<float>(std::max(1, width - 1));
    for (int x = 0; x < width; ++x) {
        // 文字颜色从左到右在三色之间渐变。
        const COLORREF column = ui::Gradient3(color_, color2_, color3_,
            static_cast<float>(x) / denominator);
        const int red = GetRValue(column);
        const int green = GetGValue(column);
        const int blue = GetBValue(column);
        for (int y = 0; y < height; ++y) {
            BYTE* p = pixels + (static_cast<size_t>(y) * static_cast<size_t>(width) +
                static_cast<size_t>(x)) * 4;
            const int coverage = std::max({ static_cast<int>(p[0]), static_cast<int>(p[1]),
                static_cast<int>(p[2]) });
            if (coverage == 0) {
                p[0] = 0;
                p[1] = 0;
                p[2] = 0;
                p[3] = 1; // 近乎全透明，但仍可接收鼠标以支持拖动。
                continue;
            }
            p[0] = static_cast<BYTE>(blue * coverage / 255);
            p[1] = static_cast<BYTE>(green * coverage / 255);
            p[2] = static_cast<BYTE>(red * coverage / 255);
            p[3] = static_cast<BYTE>(coverage);
        }
    }

    SelectObject(dc, dib);
    POINT src{ 0, 0 };
    SIZE size{ width, height };
    BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(hwnd_, screen, nullptr, &size, dc, &src, 0, &blend, ULW_ALPHA);
    SelectObject(dc, oldBitmap);

    DeleteObject(dib);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
}

LRESULT CALLBACK DesktopLyricsWindow::WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_CREATE) {
        const CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return 0;
    }
    DesktopLyricsWindow* self = reinterpret_cast<DesktopLyricsWindow*>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self == nullptr || self->hwnd_ != hwnd) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    switch (message) {
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        self->Paint();
        return 0;
    }
    case WM_LBUTTONDOWN: {
        if (self->locked_) {
            break;
        }
        RECT client{};
        GetClientRect(hwnd, &client);
        RECT closeRect{ client.right - 18, 0, client.right, 18 };
        POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        if (PtInRect(&closeRect, point)) {
            if (self->onClose_) {
                self->onClose_();
            }
            return 0;
        }
        ReleaseCapture();
        SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, lParam);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

// ===========================================================================
// FullscreenLyricsWindow
// ===========================================================================

FullscreenLyricsWindow::~FullscreenLyricsWindow() {
    Destroy();
}

bool FullscreenLyricsWindow::Create(HINSTANCE instance, CloseCallback onClose) {
    instance_ = instance;
    onClose_ = std::move(onClose);

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(backgroundColor_);
    wc.lpszClassName = L"LockKingFullscreenLyrics";
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"LockKingFullscreenLyrics",
        L"", WS_POPUP, 0, 0, 800, 600, nullptr, nullptr, instance, this);
    return hwnd_ != nullptr;
}

void FullscreenLyricsWindow::Destroy() {
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

bool FullscreenLyricsWindow::IsVisible() const {
    return hwnd_ != nullptr && IsWindowVisible(hwnd_) != FALSE;
}

void FullscreenLyricsWindow::Show(HWND anchor) {
    if (hwnd_ == nullptr) {
        return;
    }
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    if (anchor != nullptr) {
        HMONITOR monitor = MonitorFromWindow(anchor, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{ sizeof(info) };
        if (GetMonitorInfoW(monitor, &info)) {
            work = info.rcWork;
        }
    }
    SetWindowPos(hwnd_, HWND_TOPMOST, work.left, work.top,
        work.right - work.left, work.bottom - work.top, SWP_NOACTIVATE);
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
}

void FullscreenLyricsWindow::Hide() {
    if (hwnd_ != nullptr) {
        ShowWindow(hwnd_, SW_HIDE);
    }
}

void FullscreenLyricsWindow::SetLines(const std::vector<std::wstring>& lines, int currentLine) {
    if (lines.empty()) {
        lines_ = { L"暂无歌词" };
        currentLine_ = 0;
    } else {
        lines_ = lines;
        currentLine_ = currentLine < 0 ? 0 : currentLine;
        if (currentLine_ >= static_cast<int>(lines_.size())) {
            currentLine_ = static_cast<int>(lines_.size()) - 1;
        }
    }
    if (hwnd_ != nullptr) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void FullscreenLyricsWindow::SetColors(COLORREF current, COLORREF side, COLORREF background) {
    currentColor_ = current;
    sideColor_ = side;
    backgroundColor_ = background;
    if (hwnd_ != nullptr) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void FullscreenLyricsWindow::SetGradientColors(COLORREF c2, COLORREF c3) {
    currentColor2_ = c2;
    currentColor3_ = c3;
    if (hwnd_ != nullptr) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void FullscreenLyricsWindow::SetFontSize(int size) {
    fontSize_ = size < 12 ? 12 : (size > 48 ? 48 : size);
    if (hwnd_ != nullptr) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

int FullscreenLyricsWindow::Dpi() const {
    return SystemDpi();
}

void FullscreenLyricsWindow::Paint() {
    if (hwnd_ == nullptr) {
        return;
    }
    PAINTSTRUCT ps{};
    HDC target = BeginPaint(hwnd_, &ps);
    RECT client{};
    GetClientRect(hwnd_, &client);

    HBRUSH bg = CreateSolidBrush(backgroundColor_);
    FillRect(target, &client, bg);
    DeleteObject(bg);

    // 与歌词面板一致：显示当前行上下的多行歌词，当前行居中并高亮。
    const int dpi = Dpi();
    HFONT currentFont = ui::CreateUiFont(dpi, fontSize_, FW_SEMIBOLD);
    // 其他歌词不再与当前行一样大：邻近行 80%，更远的行 65%。
    HFONT sideFont = ui::CreateUiFont(dpi, (std::max)(12, fontSize_ * 4 / 5), FW_NORMAL);
    HFONT sideFarFont = ui::CreateUiFont(dpi, (std::max)(12, fontSize_ * 65 / 100), FW_NORMAL);
    const int rowHeight = ui::Scale(fontSize_ + 18, dpi);
    int visibleRows = client.bottom / rowHeight;
    if (visibleRows < 1) {
        visibleRows = 1;
    }
    const int centerRow = visibleRows / 2;
    const int firstRowTop = client.bottom / 2 - centerRow * rowHeight;
    const int sideMargin = ui::Scale(40, dpi);
    HGDIOBJ oldFont = SelectObject(target, sideFont);
    SetBkMode(target, TRANSPARENT);
    for (int row = 0; row < visibleRows; ++row) {
        const int lineIndex = currentLine_ - centerRow + row;
        if (lineIndex < 0 || lineIndex >= static_cast<int>(lines_.size())) {
            continue;
        }
        const std::wstring& text = lines_[lineIndex];
        if (text.empty()) {
            continue;
        }
        const bool current = lineIndex == currentLine_;
        const int distance = current ? 0 : (lineIndex > currentLine_ ? lineIndex - currentLine_ : currentLine_ - lineIndex);
        HFONT rowFont = current ? currentFont : (distance <= 1 ? sideFont : sideFarFont);
        RECT lineRect{ sideMargin, firstRowTop + row * rowHeight,
            client.right - sideMargin, firstRowTop + (row + 1) * rowHeight };
        SelectObject(target, rowFont);
        if (current) {
            ui::DrawGradientText(target, text, currentFont, lineRect,
                currentColor_, currentColor2_, currentColor3_,
                DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        } else {
            ui::DrawText(target, text, rowFont, lineRect, sideColor_,
                DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
    }
    SelectObject(target, oldFont);
    DeleteObject(currentFont);
    DeleteObject(sideFont);
    DeleteObject(sideFarFont);
    EndPaint(hwnd_, &ps);
}

LRESULT CALLBACK FullscreenLyricsWindow::WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_CREATE) {
        const CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return 0;
    }
    FullscreenLyricsWindow* self = reinterpret_cast<FullscreenLyricsWindow*>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self == nullptr || self->hwnd_ != hwnd) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    switch (message) {
    case WM_PAINT:
        self->Paint();
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (wParam == VK_ESCAPE && self->onClose_) {
            self->onClose_();
            return 0;
        }
        break;
    case WM_LBUTTONDBLCLK:
        if (self->onClose_) {
            self->onClose_();
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

} // namespace lockking
