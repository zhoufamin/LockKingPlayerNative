#pragma once

#include <windows.h>
#include <string>

namespace lockking::ui {

int Scale(int value, UINT dpi);
HFONT CreateUiFont(UINT dpi, int pointSize, int weight, bool mono = false);
void FillGradient(HDC dc, const RECT& rect, COLORREF start, COLORREF end, bool vertical = true);
void DrawText(HDC dc, const std::wstring& text, HFONT font, RECT rect, COLORREF color,
    UINT format = DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
std::wstring FormatTime(double seconds);
std::wstring HResultMessage(HRESULT result);

} // namespace lockking::ui
