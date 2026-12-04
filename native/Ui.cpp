#include "Ui.h"

#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace lockking::ui {

int Scale(int value, UINT dpi) {
    return MulDiv(value, static_cast<int>(dpi), 96);
}

HFONT CreateUiFont(UINT dpi, int pointSize, int weight, bool mono) {
    const int height = -MulDiv(pointSize, static_cast<int>(dpi), 72);
    return CreateFontW(height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
        mono ? L"Consolas" : L"Microsoft YaHei UI");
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

} // namespace lockking::ui
