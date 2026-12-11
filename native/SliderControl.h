#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace lockking::ui {

// 滑块向父窗口请求“自己所在位置”的皮肤背景：wParam 为目标 HDC，返回 TRUE 表示已绘制。
constexpr UINT WmSliderBackground = WM_APP + 0x5A;

struct SliderColors {
    COLORREF background = RGB(7, 30, 52);   // 控件底色
    COLORREF channel = RGB(52, 88, 113);    // 未播放轨道
    COLORREF active = RGB(82, 202, 232);    // 已播放/音量填充
    COLORREF thumb = RGB(105, 216, 244);    // 滑块
    bool useSpectrum = true;                // 进度条播放时是否用频谱渐变（皮肤关闭时用）
    bool transparent = false;               // 皮肤模式：透出父窗口皮肤图片，不铺纯色底
};

HWND CreateSliderControl(HWND parent, int id, HINSTANCE instance, bool volumeSlider);
HWND CreateEqualizerSliderControl(HWND parent, int id, HINSTANCE instance);
// 把播放器的频谱数据和峰值传入进度条，让它的颜色与起伏和频谱一致。
void SetSliderSpectrum(HWND slider, const float* levels, const float* peaks, int count);
// 设置滑块配色；传 nullptr 恢复经典配色。
void SetSliderColors(HWND slider, const SliderColors* colors);

}
