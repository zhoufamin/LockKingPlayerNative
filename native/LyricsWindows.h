#pragma once

#include <windows.h>

#include <functional>
#include <string>
#include <vector>

#include "SettingsStore.h"

namespace lockking {

// 桌面歌词：置顶、无边框、可拖动、可锁定穿透、字号/颜色可调、可自动适应宽度。
class DesktopLyricsWindow {
public:
    using CloseCallback = std::function<void()>;

    DesktopLyricsWindow() = default;
    ~DesktopLyricsWindow();

    bool Create(HINSTANCE instance, const DesktopLyricsSettings& settings, CloseCallback onClose);
    void Destroy();
    void Show();
    void Hide();
    bool IsVisible() const;

    void SetLyrics(const std::wstring& text);
    void SetLocked(bool locked);
    void SetFontSize(int size);
    void SetColor(COLORREF color);
    // 三色渐变的中间色、终点色；与起点色相同时为单色。
    void SetGradientColors(COLORREF c2, COLORREF c3);
    void SetAutoFit(bool autoFit);

    // 把当前窗口状态写回 settings（位置、可见、锁定等）。
    void SaveSettings(DesktopLyricsSettings& settings) const;

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    DesktopLyricsWindow* Self(HWND hwnd) const;
    void Paint();
    void UpdateSize();
    void ApplyExStyle();
    int Dpi() const;
    HFONT Font();

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    CloseCallback onClose_;
    std::wstring text_ = L"暂无歌词";
    int fontSize_ = 28;
    COLORREF color_ = RGB(255, 255, 255);
    COLORREF color2_ = RGB(255, 255, 255);
    COLORREF color3_ = RGB(255, 255, 255);
    bool locked_ = false;
    bool autoFit_ = true;
    HFONT font_ = nullptr;
};

// 全屏歌词：覆盖当前显示器工作区，居中大字显示当前歌词及上下句。
class FullscreenLyricsWindow {
public:
    using CloseCallback = std::function<void()>;

    FullscreenLyricsWindow() = default;
    ~FullscreenLyricsWindow();

    bool Create(HINSTANCE instance, CloseCallback onClose);
    void Destroy();
    void Show(HWND anchor);
    void Hide();
    bool IsVisible() const;

    // 传入完整歌词与当前行索引，绘制当前行上下的多行歌词。
    void SetLines(const std::vector<std::wstring>& lines, int currentLine);
    void SetColors(COLORREF current, COLORREF side, COLORREF background);
    // 当前行文字的三色渐变（中间色、终点色）。
    void SetGradientColors(COLORREF c2, COLORREF c3);
    // 字号独立设置。
    void SetFontSize(int size);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    void Paint();
    int Dpi() const;

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    CloseCallback onClose_;
    std::vector<std::wstring> lines_{ L"暂无歌词" };
    int currentLine_ = 0;
    int fontSize_ = 28;
    COLORREF currentColor_ = RGB(225, 249, 255);
    COLORREF currentColor2_ = RGB(225, 249, 255);
    COLORREF currentColor3_ = RGB(225, 249, 255);
    COLORREF sideColor_ = RGB(115, 157, 181);
    COLORREF backgroundColor_ = RGB(7, 30, 52);
};

} // namespace lockking
