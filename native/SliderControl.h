#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace lockking::ui {

HWND CreateSliderControl(HWND parent, int id, HINSTANCE instance, bool volumeSlider);
HWND CreateEqualizerSliderControl(HWND parent, int id, HINSTANCE instance);
// 把播放器的频谱数据和峰值传入进度条，让它的颜色与起伏和频谱一致。
void SetSliderSpectrum(HWND slider, const float* levels, const float* peaks, int count);

}
