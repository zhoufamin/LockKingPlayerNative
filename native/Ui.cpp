#include "Ui.h"

#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace lockking::ui {

int Scale(int value, UINT dpi) {
    return MulDiv(value, static_cast<int>(dpi), 96);
}

HFONT CreateUiFont(UINT dpi, int pointSize, int weight, bool mono, const wchar_t* faceName) {
    const int height = -MulDiv(pointSize, static_cast<int>(dpi), 72);
    const wchar_t* face = faceName != nullptr && faceName[0] != L'\0' ? faceName :
        (mono ? L"Consolas" : L"Microsoft YaHei UI");
    return CreateFontW(height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
        face);
}

void FillGradient(HDC dc, const RECT& rect, COLORREF start, COLORREF end, bool vertical) {
    TRIVERTEX vertices[2] = {
        { rect.left, rect.top, static_cast<COLOR16>(GetRValue(start) << 8),
            static_cast<COLOR16>(GetGValue(start) << 8), static_cast<COLOR16>(GetBValue(start) << 8), 0 },
        { rect.right, rect.bottom, static_cast<COLOR16>(GetRValue(end) << 8),
            static_cast<COLOR16>(GetGValue(end) << 8), static_cast<COLOR16>(GetBValue(end) << 8), 0 }
    };
    GRADIENT_RECT gradientRect = { 0, 1 };
    GradientFill(dc, vertices, 2, &gradientRect, 1, vertical ? GRADIENT_FILL_RECT_V : GRADIENT_FILL_RECT_H);
}

void DrawText(HDC dc, const std::wstring& text, HFONT font, RECT rect, COLORREF color, UINT format) {
    const HGDIOBJ oldFont = SelectObject(dc, font);
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &rect, format);
    SelectObject(dc, oldFont);
}

COLORREF Gradient3(COLORREF a, COLORREF b, COLORREF c, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    const COLORREF from = t < 0.5f ? a : b;
    const COLORREF to = t < 0.5f ? b : c;
    const float k = t < 0.5f ? t * 2.0f : (t - 0.5f) * 2.0f;
    const auto lerp = [k](int x, int y) {
        return static_cast<int>(x + (y - x) * k + 0.5f);
    };
    return RGB(lerp(GetRValue(from), GetRValue(to)),
        lerp(GetGValue(from), GetGValue(to)),
        lerp(GetBValue(from), GetBValue(to)));
}

void DrawGradientText(HDC dc, const std::wstring& text, HFONT font, const RECT& rect,
    COLORREF c1, COLORREF c2, COLORREF c3, UINT format) {
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    if (width <= 0 || height <= 0 || text.empty()) {
        return;
    }
    if (c1 == c2 && c2 == c3) {
        DrawText(dc, text, font, rect, c1, format);
        return;
    }

    // 先用白色灰度抗锯齿文字得到覆盖率，再换成渐变色的预乘 alpha。
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    HDC mem = CreateCompatibleDC(dc);
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (mem == nullptr || dib == nullptr || bits == nullptr) {
        if (dib != nullptr) {
            DeleteObject(dib);
        }
        if (mem != nullptr) {
            DeleteDC(mem);
        }
        DrawText(dc, text, font, rect, c1, format);
        return;
    }
    const HGDIOBJ oldBitmap = SelectObject(mem, dib);
    ZeroMemory(bits, static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);

    // 强制灰度抗锯齿，避免 ClearType 彩色次像素影响覆盖率。
    HFONT maskFont = nullptr;
    if (font != nullptr) {
        LOGFONTW lf{};
        if (GetObjectW(font, sizeof(lf), &lf) == sizeof(lf)) {
            lf.lfQuality = ANTIALIASED_QUALITY;
            maskFont = CreateFontIndirectW(&lf);
        }
    }
    // 字体为空时退回系统默认字体（即内存 DC 初始选中的 SYSTEM_FONT），
    // SelectObject 不接受空句柄。
    const HGDIOBJ safeFont = maskFont != nullptr ? maskFont
        : (font != nullptr ? font : GetStockObject(SYSTEM_FONT));
    const HGDIOBJ oldFont = SelectObject(mem, safeFont);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, RGB(255, 255, 255));
    RECT local{ 0, 0, width, height };
    // 量出文字实际宽度，让三色渐变覆盖文字本身，而不是整行空白。
    SIZE extent{};
    GetTextExtentPoint32W(mem, text.c_str(), static_cast<int>(text.size()), &extent);
    const int textWidth = (std::max)(1, (std::min)(static_cast<int>(extent.cx), width));
    int textStart = 0;
    if ((format & DT_CENTER) != 0) {
        textStart = (width - textWidth) / 2;
    } else if ((format & DT_RIGHT) != 0) {
        textStart = width - textWidth;
    }
    DrawTextW(mem, text.c_str(), static_cast<int>(text.size()), &local, format | DT_NOPREFIX);
    SelectObject(mem, oldFont);
    if (maskFont != nullptr) {
        DeleteObject(maskFont);
    }
    SelectObject(mem, oldBitmap);

    auto* pixels = static_cast<unsigned char*>(bits);
    const float denominator = static_cast<float>((std::max)(1, textWidth - 1));
    for (int x = 0; x < width; ++x) {
        const float t = std::clamp(static_cast<float>(x - textStart) / denominator, 0.0f, 1.0f);
        const COLORREF color = Gradient3(c1, c2, c3, t);
        const int r = GetRValue(color);
        const int g = GetGValue(color);
        const int b = GetBValue(color);
        for (int y = 0; y < height; ++y) {
            unsigned char* px = pixels +
                (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                    static_cast<std::size_t>(x)) * 4;
            int coverage = px[0];
            if (px[1] > coverage) {
                coverage = px[1];
            }
            if (px[2] > coverage) {
                coverage = px[2];
            }
            if (coverage == 0) {
                px[3] = 0;
                continue;
            }
            px[0] = static_cast<unsigned char>(b * coverage / 255);
            px[1] = static_cast<unsigned char>(g * coverage / 255);
            px[2] = static_cast<unsigned char>(r * coverage / 255);
            px[3] = static_cast<unsigned char>(coverage);
        }
    }

    SelectObject(mem, dib);
    BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    AlphaBlend(dc, rect.left, rect.top, width, height, mem, 0, 0, width, height, blend);
    SelectObject(mem, oldBitmap);
    DeleteObject(dib);
    DeleteDC(mem);
}

std::wstring FormatTime(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0.0) {
        seconds = 0.0;
    }
    const auto total = static_cast<long long>(seconds);
    const long long hours = total / 3600;
    const long long minutes = (total % 3600) / 60;
    const long long secs = total % 60;
    wchar_t buffer[32];
    if (hours > 0) {
        swprintf_s(buffer, L"%lld:%02lld:%02lld", hours, minutes, secs);
    } else {
        swprintf_s(buffer, L"%02lld:%02lld", minutes, secs);
    }
    return buffer;
}

std::wstring HResultMessage(HRESULT result) {
    wchar_t* message = nullptr;
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
        FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, static_cast<DWORD>(result), 0,
        reinterpret_cast<wchar_t*>(&message), 0, nullptr);
    std::wstring text = length != 0 && message != nullptr
        ? std::wstring(message, length)
        : L"未知系统错误";
    if (message != nullptr) {
        LocalFree(message);
    }
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ')) {
        text.pop_back();
    }
    wchar_t code[16];
    swprintf_s(code, L"0x%08lX", static_cast<unsigned long>(result));
    return text + L" (" + code + L")";
}

namespace {

struct SnapTargets {
    HWND self = nullptr;
    std::vector<RECT> rects;
};

BOOL CALLBACK CollectSnapTarget(HWND window, LPARAM param) {
    auto* set = reinterpret_cast<SnapTargets*>(param);
    if (window == set->self || !IsWindowVisible(window)) {
        return TRUE;
    }
    wchar_t className[64]{};
    GetClassNameW(window, className, _countof(className));
    const std::wstring name(className);
    if (name == L"LockKingPlayerNativeWindow" || name == L"LockKingPlayerNativePanelWindow") {
        RECT rect{};
        if (GetWindowRect(window, &rect)) {
            set->rects.push_back(rect);
        }
    }
    return TRUE;
}

} // namespace

void SnapRectToPlayerWindows(HWND self, RECT* moving) {
    SnapTargets set;
    set.self = self;
    EnumThreadWindows(GetCurrentThreadId(), CollectSnapTarget, reinterpret_cast<LPARAM>(&set));
    if (set.rects.empty()) {
        return;
    }
    const int threshold = 14;
    const int movingLeft = static_cast<int>(moving->left);
    const int movingTop = static_cast<int>(moving->top);
    const int movingRight = static_cast<int>(moving->right);
    const int movingBottom = static_cast<int>(moving->bottom);
    const auto absi = [](int value) { return value < 0 ? -value : value; };
    int bestDx = 0;
    bool hasDx = false;
    int bestAbsDx = threshold + 1;
    int bestDy = 0;
    bool hasDy = false;
    int bestAbsDy = threshold + 1;
    for (const RECT& target : set.rects) {
        const int dx[4] = { target.left - movingLeft, target.right - movingRight,
            target.right - movingLeft, target.left - movingRight };
        for (int delta : dx) {
            if (absi(delta) <= threshold && absi(delta) < bestAbsDx) {
                bestAbsDx = absi(delta);
                bestDx = delta;
                hasDx = true;
            }
        }
        const int dy[4] = { target.top - movingTop, target.bottom - movingBottom,
            target.bottom - movingTop, target.top - movingBottom };
        for (int delta : dy) {
            if (absi(delta) <= threshold && absi(delta) < bestAbsDy) {
                bestAbsDy = absi(delta);
                bestDy = delta;
                hasDy = true;
            }
        }
    }
    if (hasDx) {
        moving->left += bestDx;
        moving->right += bestDx;
    }
    if (hasDy) {
        moving->top += bestDy;
        moving->bottom += bestDy;
    }
}

namespace {

constexpr wchar_t HandCursorPreviousProcProperty[] = L"LockKingUiHandCursorPreviousProc";

LRESULT CALLBACK HandCursorProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_SETCURSOR && IsWindowEnabled(hwnd)) {
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return TRUE;
    }
    const auto previous = reinterpret_cast<WNDPROC>(GetPropW(hwnd, HandCursorPreviousProcProperty));
    return CallWindowProcW(previous, hwnd, message, wParam, lParam);
}

} // namespace

void SubclassHandCursor(HWND window) {
    if (window == nullptr || GetPropW(window, HandCursorPreviousProcProperty) != nullptr) {
        return;
    }
    const LONG_PTR previous = GetWindowLongPtrW(window, GWLP_WNDPROC);
    SetPropW(window, HandCursorPreviousProcProperty, reinterpret_cast<HANDLE>(previous));
    SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&HandCursorProc));
}

} // namespace lockking::ui
