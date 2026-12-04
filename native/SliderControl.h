#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace lockking::ui {

HWND CreateSliderControl(HWND parent, int id, HINSTANCE instance, bool volumeSlider);
HWND CreateEqualizerSliderControl(HWND parent, int id, HINSTANCE instance);

}
