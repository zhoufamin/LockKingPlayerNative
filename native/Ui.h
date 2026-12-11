#pragma once

#include <windows.h>
#include <string>

namespace lockking::ui {

int Scale(int value, UINT dpi);
HFONT CreateUiFont(UINT dpi, int pointSize, int weight, bool mono = false,
    const wchar_t* faceName = nullptr);
void FillGradient(HDC dc, const RECT& rect, COLORREF start, COLORREF end, bool vertical = true);
void DrawText(HDC dc, const std::wstring& text, HFONT font, RECT rect, COLORREF color,
    UINT format = DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
// 三色渐变：t=0 取 a，t=0.5 取 b，t=1 取 c。
COLORREF Gradient3(COLORREF a, COLORREF b, COLORREF c, float t);
// 从左到右的三色渐变文字；三色相同时退化为普通单色绘制。
void DrawGradientText(HDC dc, const std::wstring& text, HFONT font, const RECT& rect,
    COLORREF c1, COLORREF c2, COLORREF c3, UINT format);
std::wstring FormatTime(double seconds);
std::wstring HResultMessage(HRESULT result);
// 拖动对话框/窗口时吸附对齐到本进程播放器的主窗口与面板窗口边缘。
void SnapRectToPlayerWindows(HWND self, RECT* moving);
// 给控件加上手形光标：子类化后只拦截 WM_SETCURSOR，禁用状态的控件仍走原光标。
// 重复调用同一窗口无副作用。
void SubclassHandCursor(HWND window);

} // namespace lockking::ui
