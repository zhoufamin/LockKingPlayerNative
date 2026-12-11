#define NOMINMAX
#include "LyricsWindows.h"

#include <algorithm>
#include <cmath>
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

// 卡拉OK未唱部分：按百分比压暗目标颜色。
COLORREF DimmedColor(COLORREF color, int percent) {
    return RGB(GetRValue(color) * percent / 100, GetGValue(color) * percent / 100,
        GetBValue(color) * percent / 100);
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

void DesktopLyricsWindow::SetLines(const std::vector<std::wstring>& lines, int currentLine) {
    if (lines.empty()) {
        SetLyrics(L"暂无歌词");
        return;
    }
    const int index = std::clamp(currentLine, 0, static_cast<int>(lines.size()) - 1);
    if (!multiLine_) {
        SetLyrics(lines[static_cast<std::size_t>(index)]);
        return;
    }
    lines_ = lines;
    currentLine_ = index;
    UpdateSize();
    Paint();
}

void DesktopLyricsWindow::SetDisplayMode(bool multiLine) {
    if (multiLine_ == multiLine) {
        return;
    }
    multiLine_ = multiLine;
    if (hwnd_ != nullptr) {
        UpdateSize();
        Paint();
    }
}

void DesktopLyricsWindow::SetKaraokeProgress(double progress) {
    if (std::abs(karaokeProgress_ - progress) < 0.001) {
        return;
    }
    karaokeProgress_ = progress;
    if (hwnd_ != nullptr) {
        Paint();
    }
}

void DesktopLyricsWindow::SetPaddingX(int padding) {
    if (paddingX_ == padding) {
        return;
    }
    paddingX_ = padding;
    if (hwnd_ != nullptr) {
        UpdateSize();
        Paint();
    }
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

void DesktopLyricsWindow::SetFontFace(const wchar_t* face) {
    if (face == nullptr || face[0] == L'\0' || face_ == face) {
        return;
    }
    face_ = face;
    if (hwnd_ != nullptr) {
        font_ = Font();
        UpdateSize();
        Paint();
    }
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
        DEFAULT_PITCH | FF_DONTCARE,
        face_.empty() ? L"Microsoft YaHei UI" : face_.c_str());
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
    if (hwnd_ == nullptr || font_ == nullptr) {
        return;
    }
    HDC dc = GetDC(hwnd_);
    if (dc == nullptr) {
        return;
    }
    HGDIOBJ oldFont = SelectObject(dc, font_);
    int maxWidth = 0;
    int textHeight = 0;
    int rows = 1;
    if (multiLine_ && !lines_.empty()) {
        const int count = static_cast<int>(lines_.size());
        const int current = std::clamp(currentLine_, 0, count - 1);
        // 两排滚动：当前句与下一句；某排唱完后立即装入再下一句。
        const bool hasNext = current + 1 < count;
        rows = hasNext ? 2 : 1;
        const int topIndex = hasNext && (current % 2) == 1 ? current + 1 : current;
        const int bottomIndex = hasNext ? ((current % 2) == 1 ? current : current + 1) : current;
        for (int row = 0; row < rows; ++row) {
            const int index = row == 0 ? topIndex : bottomIndex;
            const std::wstring& line = lines_[static_cast<std::size_t>(index)];
            if (line.empty()) {
                continue;
            }
            SIZE size{};
            GetTextExtentPoint32W(dc, line.c_str(), static_cast<int>(line.size()), &size);
            maxWidth = std::max(maxWidth, static_cast<int>(size.cx));
            textHeight = std::max(textHeight, static_cast<int>(size.cy));
        }
    } else {
        SIZE size{};
        if (!text_.empty()) {
            GetTextExtentPoint32W(dc, text_.c_str(), static_cast<int>(text_.size()), &size);
        }
        maxWidth = size.cx;
        textHeight = size.cy;
    }
    SelectObject(dc, oldFont);
    ReleaseDC(hwnd_, dc);

    if (textHeight <= 0) {
        textHeight = MulDiv(fontSize_, Dpi(), 72);
    }
    const int rowHeight = textHeight + ui::Scale(6, Dpi());
    int wantW = maxWidth + 2 * ui::Scale(paddingX_, Dpi()) + ui::Scale(8, Dpi());
    int wantH = rows * rowHeight + ui::Scale(4, Dpi());
    RECT rect{};
    GetWindowRect(hwnd_, &rect);
    if (!autoFit_) {
        wantW = rect.right - rect.left;
    }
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
    const UINT baseFlags = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX;
    const int rowInset = ui::Scale(8, Dpi());
    // 每排文字各自的渐变范围：每排都完整显示三种颜色。
    struct GradientSpan {
        int top = 0;
        int bottom = 0;
        int left = 0;
        int span = 1;
    };
    GradientSpan spans[2];
    int spanCount = 0;
    if (font_ != nullptr && multiLine_ && !lines_.empty()) {
        // 两排滚动：当前句与下一句；某排唱完后立即换成再下一句。
        // 上排固定靠左、下排固定靠右，位置不随演唱交替。
        const int count = static_cast<int>(lines_.size());
        const int current = std::clamp(currentLine_, 0, count - 1);
        const bool hasNext = current + 1 < count;
        const int rows = hasNext ? 2 : 1;
        const int topIndex = hasNext && (current % 2) == 1 ? current + 1 : current;
        const int bottomIndex = hasNext ? ((current % 2) == 1 ? current : current + 1) : current;
        const HGDIOBJ oldFont = SelectObject(dc, font_);
        TEXTMETRICW metrics{};
        GetTextMetricsW(dc, &metrics);
        const int rowHeight = metrics.tmHeight + ui::Scale(6, Dpi());
        const int top = (height - rows * rowHeight) / 2;
        for (int row = 0; row < rows; ++row) {
            const int index = row == 0 ? topIndex : bottomIndex;
            const bool currentRow = index == current;
            RECT rowRect{ rowInset, top + row * rowHeight,
                width - rowInset, top + (row + 1) * rowHeight };
            const UINT flags = rows == 1 ? (DT_CENTER | baseFlags) :
                (row == 0 ? (DT_LEFT | baseFlags) : (DT_RIGHT | baseFlags));
            const std::wstring& line = lines_[static_cast<std::size_t>(index)];
            SIZE textSize{};
            GetTextExtentPoint32W(dc, line.c_str(), static_cast<int>(line.size()), &textSize);
            int textLeft = rowRect.left;
            if (rows == 1) {
                textLeft = rowRect.left + ((rowRect.right - rowRect.left) - textSize.cx) / 2;
            } else if (row == 1) {
                textLeft = rowRect.right - textSize.cx;
            }
            if (spanCount < 2) {
                spans[spanCount].top = static_cast<int>(rowRect.top);
                spans[spanCount].bottom = static_cast<int>(rowRect.bottom);
                spans[spanCount].left = textLeft;
                spans[spanCount].span = (std::max)(1, static_cast<int>(textSize.cx));
                ++spanCount;
            }
            // 卡拉OK：只有当前行扫光；另一排总是待唱句，压暗等待。
            // 当前句唱完后该排会立即装入再下一句，因此不存在停留的已唱排。
            if (karaokeProgress_ >= 0.0 && currentRow) {
                SetTextColor(dc, RGB(178, 178, 178));
                DrawTextW(dc, line.c_str(), static_cast<int>(line.size()), &rowRect, flags);
                if (karaokeProgress_ > 0.0) {
                    // 扫光范围按文字实际宽度计算，避免从行首空白开始、导致进度与歌词不同步。
                    const int sweepRight = textLeft +
                        static_cast<int>(static_cast<double>(textSize.cx) * karaokeProgress_);
                    IntersectClipRect(dc, textLeft, rowRect.top, sweepRight, rowRect.bottom);
                    SetTextColor(dc, RGB(255, 255, 255));
                    DrawTextW(dc, line.c_str(), static_cast<int>(line.size()), &rowRect, flags);
                    SelectClipRgn(dc, nullptr);
                }
            } else if (karaokeProgress_ >= 0.0) {
                // 待唱的下一句压暗等待。
                SetTextColor(dc, RGB(178, 178, 178));
                DrawTextW(dc, line.c_str(), static_cast<int>(line.size()), &rowRect, flags);
            } else {
                SetTextColor(dc, RGB(255, 255, 255));
                DrawTextW(dc, line.c_str(), static_cast<int>(line.size()), &rowRect, flags);
            }
        }
        SelectObject(dc, oldFont);
    } else if (font_ != nullptr) {
        RECT textRect{ 0, 0, width, height };
        textRect.left += ui::Scale(8, Dpi());
        textRect.right -= ui::Scale(8, Dpi());
        const HGDIOBJ oldFont = SelectObject(dc, font_);
        SIZE textSize{};
        GetTextExtentPoint32W(dc, text_.c_str(), static_cast<int>(text_.size()), &textSize);
        const int textLeft = textRect.left +
            ((textRect.right - textRect.left) - textSize.cx) / 2;
        if (karaokeProgress_ >= 0.0) {
            SetTextColor(dc, RGB(178, 178, 178));
            DrawTextW(dc, text_.c_str(), static_cast<int>(text_.size()), &textRect,
                DT_CENTER | baseFlags);
            if (karaokeProgress_ > 0.0) {
                // 扫光按文字实际宽度推进，进度与歌词同步。
                const int sweepRight = textLeft +
                    static_cast<int>(static_cast<double>(textSize.cx) * karaokeProgress_);
                IntersectClipRect(dc, textLeft, textRect.top, sweepRight, textRect.bottom);
                SetTextColor(dc, RGB(255, 255, 255));
                DrawTextW(dc, text_.c_str(), static_cast<int>(text_.size()), &textRect,
                    DT_CENTER | baseFlags);
                SelectClipRgn(dc, nullptr);
            }
        } else {
            SetTextColor(dc, RGB(255, 255, 255));
            DrawTextW(dc, text_.c_str(), static_cast<int>(text_.size()), &textRect,
                DT_CENTER | baseFlags);
        }
        spans[0].top = 0;
        spans[0].bottom = height;
        spans[0].left = textLeft;
        spans[0].span = (std::max)(1, static_cast<int>(textSize.cx));
        spanCount = 1;
        SelectObject(dc, oldFont);
    }

    // 先解选位图，确保 GDI 绘制已写入 DIB，再处理像素。
    SelectObject(dc, oldBitmap);

    auto* pixels = static_cast<BYTE*>(bits);
    // 每排文字都完整铺开三色渐变，上下两排在相同位置显示相同颜色。
    std::vector<COLORREF> colorRow0(static_cast<std::size_t>(std::max(1, width)));
    std::vector<COLORREF> colorRow1(static_cast<std::size_t>(std::max(1, width)));
    const auto fillRow = [&](const GradientSpan& span, std::vector<COLORREF>& colors) {
        const float denominator = static_cast<float>(std::max(1, span.span - 1));
        for (int x = 0; x < width; ++x) {
            float t = static_cast<float>(x - span.left) / denominator;
            t = std::clamp(t, 0.0f, 1.0f);
            colors[static_cast<std::size_t>(x)] = ui::Gradient3(color_, color2_, color3_, t);
        }
    };
    if (spanCount > 0) {
        fillRow(spans[0], colorRow0);
    } else {
        GradientSpan full{ 0, height, 0, (std::max)(1, width) };
        fillRow(full, colorRow0);
    }
    if (spanCount > 1) {
        fillRow(spans[1], colorRow1);
    }
    const int bottomRowTop = spanCount > 1 ? spans[1].top : height;
    for (int x = 0; x < width; ++x) {
        const COLORREF columnTop = colorRow0[static_cast<std::size_t>(x)];
        const COLORREF columnBottom = spanCount > 1 ? colorRow1[static_cast<std::size_t>(x)] : columnTop;
        const int redTop = GetRValue(columnTop);
        const int greenTop = GetGValue(columnTop);
        const int blueTop = GetBValue(columnTop);
        const int redBottom = GetRValue(columnBottom);
        const int greenBottom = GetGValue(columnBottom);
        const int blueBottom = GetBValue(columnBottom);
        for (int y = 0; y < height; ++y) {
            const bool bottomRow = y >= bottomRowTop;
            const int red = bottomRow ? redBottom : redTop;
            const int green = bottomRow ? greenBottom : greenTop;
            const int blue = bottomRow ? blueBottom : blueTop;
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

void FullscreenLyricsWindow::SetFontFace(const wchar_t* face) {
    if (face == nullptr || face[0] == L'\0' || face_ == face) {
        return;
    }
    face_ = face;
    if (hwnd_ != nullptr) {
        InvalidateRect(hwnd_, nullptr, TRUE);
    }
}

void FullscreenLyricsWindow::SetKaraokeProgress(double progress) {
    if (std::abs(karaokeProgress_ - progress) < 0.001) {
        return;
    }
    karaokeProgress_ = progress;
    if (hwnd_ != nullptr) {
        // 仅重绘当前行所在区域，减少整窗刷新。
        RECT client{};
        GetClientRect(hwnd_, &client);
        const int rowHeight = ui::Scale(fontSize_ + 18, Dpi());
        int visibleRows = client.bottom / rowHeight;
        if (visibleRows < 1) {
            visibleRows = 1;
        }
        const int centerRow = visibleRows / 2;
        const int top = client.bottom / 2 - centerRow * rowHeight;
        RECT area{ 0, top + centerRow * rowHeight, client.right,
            top + (centerRow + 1) * rowHeight };
        InvalidateRect(hwnd_, &area, FALSE);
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
    HDC windowDc = BeginPaint(hwnd_, &ps);
    RECT client{};
    GetClientRect(hwnd_, &client);

    // 双缓冲：卡拉OK扫光高频刷新时避免整窗闪烁。
    HDC target = CreateCompatibleDC(windowDc);
    HBITMAP bitmap = CreateCompatibleBitmap(windowDc,
        (std::max)(1, static_cast<int>(client.right)),
        (std::max)(1, static_cast<int>(client.bottom)));
    const HGDIOBJ oldBitmap = SelectObject(target, bitmap);

    HBRUSH bg = CreateSolidBrush(backgroundColor_);
    FillRect(target, &client, bg);
    DeleteObject(bg);

    // 与歌词面板一致：显示当前行上下的多行歌词，当前行居中并高亮。
    const int dpi = Dpi();
    const wchar_t* face = face_.empty() ? nullptr : face_.c_str();
    HFONT currentFont = ui::CreateUiFont(dpi, fontSize_, FW_SEMIBOLD, false, face);
    // 其他歌词不再与当前行一样大：邻近行 80%，更远的行 65%。
    HFONT sideFont = ui::CreateUiFont(dpi, (std::max)(12, fontSize_ * 4 / 5), FW_NORMAL, false, face);
    HFONT sideFarFont = ui::CreateUiFont(dpi, (std::max)(12, fontSize_ * 65 / 100), FW_NORMAL, false, face);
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
            const UINT textFormat = DT_CENTER | DT_SINGLELINE | DT_VCENTER |
                DT_END_ELLIPSIS | DT_NOPREFIX;
            if (karaokeProgress_ >= 0.0) {
                // 未唱部分同样用渐变抗锯齿绘制（仅压暗颜色），与扫光笔画重合，消除灰字阴影。
                ui::DrawGradientText(target, text, currentFont, lineRect,
                    DimmedColor(currentColor_, 70), DimmedColor(currentColor2_, 70),
                    DimmedColor(currentColor3_, 70), textFormat);
                if (karaokeProgress_ > 0.0) {
                    // 扫光按文字实际宽度推进；文字居中，需从文字左边缘开始。
                    SIZE textExtent{};
                    const HGDIOBJ oldTextFont = SelectObject(target, currentFont);
                    GetTextExtentPoint32W(target, text.c_str(),
                        static_cast<int>(text.size()), &textExtent);
                    SelectObject(target, oldTextFont);
                    const int textWidth = (std::min)(static_cast<int>(textExtent.cx),
                        static_cast<int>(lineRect.right - lineRect.left));
                    const int textLeft = lineRect.left +
                        (static_cast<int>(lineRect.right - lineRect.left) - textWidth) / 2;
                    const int sweepRight = textLeft + static_cast<int>(
                        static_cast<double>(textWidth) * karaokeProgress_);
                    IntersectClipRect(target, textLeft, lineRect.top, sweepRight, lineRect.bottom);
                    ui::DrawGradientText(target, text, currentFont, lineRect,
                        currentColor_, currentColor2_, currentColor3_, textFormat);
                    SelectClipRgn(target, nullptr);
                }
            } else {
                ui::DrawGradientText(target, text, currentFont, lineRect,
                    currentColor_, currentColor2_, currentColor3_, textFormat);
            }
        } else {
            ui::DrawText(target, text, rowFont, lineRect, sideColor_,
                DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
    }
    SelectObject(target, oldFont);
    DeleteObject(currentFont);
    DeleteObject(sideFont);
    DeleteObject(sideFarFont);

    BitBlt(windowDc, 0, 0, client.right, client.bottom, target, 0, 0, SRCCOPY);
    SelectObject(target, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(target);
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
