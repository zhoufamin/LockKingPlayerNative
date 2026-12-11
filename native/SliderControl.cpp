#include "SliderControl.h"
#include "Ui.h"
#include <windowsx.h>
#include <commctrl.h>
#include <algorithm>
#include <cmath>
#include <vector>

namespace lockking::ui {
namespace {

constexpr wchar_t SliderClassName[] = L"LockKingNativeSlider";
constexpr COLORREF SliderBackground = RGB(7, 30, 52);
constexpr int SliderSpectrumBands = 64;

// HSV 取色：沿色相过渡，避免 RGB 直接插值出现浑浊的中间色和明显接缝。
COLORREF HsvToRgb(float h, float s, float v) {
    const float c = v * s;
    const float hp = h / 60.0f;
    const float x = c * (1.0f - std::fabs(std::fmod(hp, 2.0f) - 1.0f));
    float rf = 0.0f;
    float gf = 0.0f;
    float bf = 0.0f;
    if (hp < 1.0f) {
        rf = c; gf = x;
    } else if (hp < 2.0f) {
        rf = x; gf = c;
    } else if (hp < 3.0f) {
        gf = c; bf = x;
    } else if (hp < 4.0f) {
        gf = x; bf = c;
    } else if (hp < 5.0f) {
        rf = x; bf = c;
    } else {
        rf = c; bf = x;
    }
    const float m = v - c;
    return RGB(
        static_cast<int>((rf + m) * 255.0f + 0.5f),
        static_cast<int>((gf + m) * 255.0f + 0.5f),
        static_cast<int>((bf + m) * 255.0f + 0.5f));
}

struct SliderState {
    int minimum = 0;
    int maximum = 100;
    int position = 0;
    int pageSize = 10;
    int lineSize = 1;
    bool volume = false;
    bool vertical = false;
    bool dragging = false;
    float levels[SliderSpectrumBands] = {};
    float peaks[SliderSpectrumBands] = {};
    int levelCount = 0;
    // 平滑后的频谱能量：快攻慢放，让前端眼形随频谱峰值张开、回落。
    float energy = 0.0f;
    // 皮肤配色；hasColors=false 时使用经典硬编码配色。
    SliderColors colors;
    bool hasColors = false;
};

SliderState* State(HWND hwnd) {
    return reinterpret_cast<SliderState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

int ClampPosition(const SliderState& state, int value) {
    return std::clamp(value, state.minimum, state.maximum);
}

int ThumbRadius(const SliderState& state) {
    return state.volume ? 5 : 4;
}

RECT ThumbRectangle(HWND hwnd, const SliderState& state) {
    RECT client{};
    GetClientRect(hwnd, &client);
    const int radius = ThumbRadius(state);
    const int range = std::max(1, state.maximum - state.minimum);
    if (state.vertical) {
        const int top = radius;
        const int bottom = std::max(top, static_cast<int>(client.bottom) - radius);
        const int centerX = client.right / 2;
        const int centerY = bottom - (state.position - state.minimum) * (bottom - top) / range;
        return RECT{ centerX - radius, centerY - radius, centerX + radius, centerY + radius };
    }
    const int left = radius;
    const int right = std::max(left, static_cast<int>(client.right) - radius);
    const int centerX = left + (state.position - state.minimum) * (right - left) / range;
    const int centerY = client.bottom / 2;
    return RECT{ centerX - radius, centerY - radius, centerX + radius, centerY + radius };
}

void NotifyParent(HWND hwnd, UINT action) {
    const SliderState* state = State(hwnd);
    const UINT message = state != nullptr && state->vertical ? WM_VSCROLL : WM_HSCROLL;
    SendMessageW(GetParent(hwnd), message, MAKEWPARAM(action, 0), reinterpret_cast<LPARAM>(hwnd));
}

void SetPosition(HWND hwnd, SliderState& state, int value, bool notify, UINT action = TB_THUMBTRACK) {
    const int next = ClampPosition(state, value);
    if (next != state.position) {
        state.position = next;
        InvalidateRect(hwnd, nullptr, FALSE);
    }
    if (notify) {
        NotifyParent(hwnd, action);
    }
}

void UpdateFromMouse(HWND hwnd, SliderState& state, int x, int y) {
    RECT client{};
    GetClientRect(hwnd, &client);
    const int radius = ThumbRadius(state);
    if (state.vertical) {
        const int top = radius;
        const int bottom = std::max(top, static_cast<int>(client.bottom) - radius);
        const int position = bottom > top
            ? state.minimum + static_cast<int>((static_cast<double>(bottom - y) / (bottom - top)) *
                (state.maximum - state.minimum) + 0.5)
            : state.minimum;
        SetPosition(hwnd, state, position, true);
        return;
    }
    const int left = radius;
    const int right = std::max(left, static_cast<int>(client.right) - radius);
    const int position = right > left
        ? state.minimum + static_cast<int>((static_cast<double>(x - left) / (right - left)) *
            (state.maximum - state.minimum) + 0.5)
        : state.minimum;
    SetPosition(hwnd, state, position, true);
}

void FillRoundedRectangle(HDC dc, const RECT& rect, COLORREF start, COLORREF end, int radius, bool vertical) {
    HRGN shape = CreateRoundRectRgn(rect.left, rect.top, rect.right + 1, rect.bottom + 1, radius, radius);
    // GradientFill 在 32 位 DIB + 裁剪区下有时会静默失败，先用单色铺满圆角区域兜底。
    const HBRUSH solid = CreateSolidBrush(start);
    FillRgn(dc, shape, solid);
    DeleteObject(solid);
    SelectClipRgn(dc, shape);
    FillGradient(dc, rect, start, end, vertical);
    SelectClipRgn(dc, nullptr);
    DeleteObject(shape);
}

void PaintSlider(HWND hwnd, const SliderState& state) {
    PAINTSTRUCT paint{};
    HDC target = BeginPaint(hwnd, &paint);
    RECT client{};
    GetClientRect(hwnd, &client);
    if (client.right <= 0 || client.bottom <= 0) {
        EndPaint(hwnd, &paint);
        return;
    }

    // 先画到内存位图，方便对水滴边缘做抗锯齿。
    HDC dc = CreateCompatibleDC(target);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = client.right;
    bmi.bmiHeader.biHeight = -client.bottom;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(target, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib == nullptr || bits == nullptr) {
        DeleteDC(dc);
        EndPaint(hwnd, &paint);
        return;
    }
    const HGDIOBJ oldBitmap = SelectObject(dc, dib);

    bool skinBackground = false;
    if (state.hasColors && state.colors.transparent) {
        skinBackground = SendMessageW(GetParent(hwnd), WmSliderBackground,
            reinterpret_cast<WPARAM>(dc), reinterpret_cast<LPARAM>(hwnd)) != 0;
    }
    if (!skinBackground) {
        const COLORREF backColor = state.hasColors
            ? state.colors.background
            : (state.vertical ? RGB(5, 24, 43) : SliderBackground);
        const HBRUSH background = CreateSolidBrush(backColor);
        FillRect(dc, &client, background);
        DeleteObject(background);
    }

    const RECT thumb = ThumbRectangle(hwnd, state);
    const int radius = ThumbRadius(state);
    const bool enabled = IsWindowEnabled(hwnd) != FALSE;
    const COLORREF inactive = !enabled ? RGB(69, 80, 88)
        : (state.hasColors ? state.colors.channel : RGB(52, 88, 113));
    const COLORREF activeColor = !enabled ? RGB(120, 139, 150)
        : (state.hasColors ? state.colors.active : RGB(82, 202, 232));
    const COLORREF activeColor2 = !enabled ? RGB(96, 112, 122)
        : (state.hasColors ? state.colors.active : RGB(31, 139, 196));
    const COLORREF thumbColor = !enabled ? RGB(177, 189, 196)
        : (state.hasColors ? state.colors.thumb : RGB(105, 216, 244));
    const COLORREF thumbColor2 = !enabled ? RGB(125, 139, 147)
        : (state.hasColors ? state.colors.thumb : RGB(34, 145, 205));
    if (state.vertical) {
        const int centerX = client.right / 2;
        RECT track{ centerX - 2, radius, centerX + 2,
            std::max(radius, static_cast<int>(client.bottom) - radius) };
        FillRoundedRectangle(dc, track, inactive, inactive, 4, true);
    } else {
        const int centerY = client.bottom / 2;
        // 进度条下方铺一层贴近底色的底槽，只做背景，不抢彩条。
        const int trackHalf = state.volume ? 2 : 3;
        RECT track{ radius, centerY - trackHalf, std::max(radius, static_cast<int>(client.right) - radius), centerY + trackHalf };
        // 轨道底槽：皮肤模式下播放/停止都用同一个主题暗色，保持一致。
        const COLORREF trackBack = skinBackground && state.hasColors
            ? state.colors.channel : inactive;
        FillRoundedRectangle(dc, track, trackBack, trackBack, trackHalf * 2, false);
        RECT active = track;
        active.right = std::max(active.left, (thumb.left + thumb.right) / 2);
        if (active.right > active.left) {
            if (enabled && !state.volume && (!state.hasColors || state.colors.useSpectrum)) {
                // 经典模式：用频谱做进度条：填充段是一条横向迷你频谱，
                // 每一列按对应频段的能量决定高度，配色和参考图一致。
                const int startX = static_cast<int>(track.left);
                const int headX = static_cast<int>(active.right);
                if (headX > startX) {
                    const int width = static_cast<int>(client.right);
                    const int height = static_cast<int>(client.bottom);
                    const float cy = static_cast<float>(height) * 0.5f;
                    const float span = static_cast<float>(std::max(1, headX - startX));
                    auto* pixels = static_cast<unsigned char*>(bits);
                    const auto blendPixel = [&](int x, int y, int r, int g, int b, float alpha) {
                        unsigned char* px = pixels +
                            (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                                static_cast<std::size_t>(x)) * 4;
                        const float keep = 1.0f - alpha;
                        px[0] = static_cast<unsigned char>(std::lround(b * alpha + px[0] * keep));
                        px[1] = static_cast<unsigned char>(std::lround(g * alpha + px[1] * keep));
                        px[2] = static_cast<unsigned char>(std::lround(r * alpha + px[2] * keep));
                    };
                    // 完整一圈色相（蓝210° → 黄60° → 粉330° → 蓝210°）匀速过渡：
                    // 饱和度、亮度恒定，没有暗带，任何位置都没有明显接缝。
                    const auto barColor = [](float t) -> COLORREF {
                        float h = 210.0f - 360.0f * std::clamp(t, 0.0f, 1.0f);
                        if (h < 0.0f) {
                            h += 360.0f;
                        }
                        return HsvToRgb(h, 1.0f, 1.0f);
                    };
                    // 只取最强的一个频段，让条身保持水平，不向上起伏。
                    const float half = 3.0f;
                    // 像第二个频谱一样持续向前推：整条色带缓慢、平滑地向右流动。
                    // 用 64 位计数：GetTickCount 约每 49.7 天回绕一次，
                    // 会让色带相位在那一刻跳变。
                    const float animationTime =
                        static_cast<float>(GetTickCount64() % 100000) / 1000.0f;
                    const float phase = std::fmod(animationTime * 0.45f, 1.0f);
                    for (int x = startX; x < headX; ++x) {
                        const float base = std::clamp(
                            static_cast<float>(x - startX) / span, 0.0f, 1.0f);
                        const float u = std::fmod(base - phase + 1.0f, 1.0f);
                        const COLORREF color = barColor(u);
                        const float br = static_cast<float>(GetRValue(color));
                        const float bg = static_cast<float>(GetGValue(color));
                        const float bb = static_cast<float>(GetBValue(color));
                        // 前后两端做圆角（胶囊形），与底槽的圆角一致。
                        const auto capHalfAt = [&](float distance) {
                            if (distance >= half) {
                                return half;
                            }
                            const float k = std::max(0.0f, half - distance) / half;
                            return half * std::sqrt(std::max(0.0f, 1.0f - k * k));
                        };
                        const float columnHalf = std::min(
                            capHalfAt(static_cast<float>(x - startX) + 0.5f),
                            capHalfAt(static_cast<float>(headX - x) - 0.5f));
                        for (int y = 0; y < height; ++y) {
                            const float overlap =
                                std::min(static_cast<float>(y) + 1.0f, cy + columnHalf) -
                                std::max(static_cast<float>(y), cy - columnHalf);
                            if (overlap <= 0.0f) {
                                continue;
                            }
                            blendPixel(x, y,
                                static_cast<int>(br), static_cast<int>(bg), static_cast<int>(bb),
                                std::min(1.0f, overlap));
                        }
                    }
                }
            } else {
                FillRoundedRectangle(dc, active, activeColor, activeColor2, 4, false);
            }
        }
    }

    if (state.volume || state.vertical) {
        FillRoundedRectangle(dc, thumb, thumbColor, thumbColor2, radius * 2, true);
    }

    BitBlt(target, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBitmap);
    DeleteObject(dib);
    DeleteDC(dc);
    EndPaint(hwnd, &paint);
}

LRESULT CALLBACK SliderProcedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    SliderState* state = State(hwnd);
    switch (message) {
    case WM_NCCREATE: {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        auto* newState = new SliderState;
        const INT_PTR mode = reinterpret_cast<INT_PTR>(create->lpCreateParams);
        newState->volume = mode == 1;
        newState->vertical = mode == 2;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(newState));
        return TRUE;
    }
    case WM_NCDESTROY:
        KillTimer(hwnd, 1);
        delete state;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_TIMER:
        if (wParam == 1) {
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        break;
    case WM_SETCURSOR:
        if (IsWindowEnabled(hwnd)) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        }
        break;
    case WM_PAINT:
        if (state != nullptr) {
            PaintSlider(hwnd, *state);
        }
        return 0;
    case WM_SIZE:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_ENABLE:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS;
    case TBM_GETPOS:
        return state != nullptr ? state->position : 0;
    case TBM_SETPOS:
        if (state != nullptr) {
            SetPosition(hwnd, *state, static_cast<int>(lParam), false);
            if (wParam) {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return TRUE;
    case TBM_GETRANGEMIN:
        return state != nullptr ? state->minimum : 0;
    case TBM_GETRANGEMAX:
        return state != nullptr ? state->maximum : 100;
    case TBM_SETRANGEMIN:
        if (state != nullptr) {
            state->minimum = static_cast<int>(lParam);
            state->position = ClampPosition(*state, state->position);
            if (wParam) InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case TBM_SETRANGEMAX:
        if (state != nullptr) {
            state->maximum = static_cast<int>(lParam);
            state->position = ClampPosition(*state, state->position);
            if (wParam) InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case TBM_SETRANGE:
        if (state != nullptr) {
            state->minimum = static_cast<short>(LOWORD(lParam));
            state->maximum = static_cast<short>(HIWORD(lParam));
            state->position = ClampPosition(*state, state->position);
            if (wParam) InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case TBM_SETPAGESIZE:
        if (state != nullptr) state->pageSize = std::max(1, static_cast<int>(lParam));
        return 0;
    case TBM_SETLINESIZE:
        if (state != nullptr) state->lineSize = std::max(1, static_cast<int>(lParam));
        return 0;
    case TBM_GETTHUMBRECT:
        if (state != nullptr && lParam != 0) {
            *reinterpret_cast<RECT*>(lParam) = ThumbRectangle(hwnd, *state);
        }
        return 0;
    case TBM_GETCHANNELRECT:
        if (state != nullptr && lParam != 0) {
            RECT client{};
            GetClientRect(hwnd, &client);
            const int radius = ThumbRadius(*state);
            if (state->vertical) {
                *reinterpret_cast<RECT*>(lParam) = RECT{ client.right / 2 - 2, radius,
                    client.right / 2 + 2, client.bottom - radius };
            } else {
                *reinterpret_cast<RECT*>(lParam) = RECT{ radius, client.bottom / 2 - 2,
                    client.right - radius, client.bottom / 2 + 2 };
            }
        }
        return 0;
    case WM_LBUTTONDOWN:
        if (state != nullptr && IsWindowEnabled(hwnd)) {
            state->dragging = true;
            SetCapture(hwnd);
            UpdateFromMouse(hwnd, *state, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        }
        return 0;
    case WM_MOUSEMOVE:
        if (state != nullptr && state->dragging && GetCapture() == hwnd) {
            UpdateFromMouse(hwnd, *state, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        }
        return 0;
    case WM_LBUTTONUP:
        if (state != nullptr && state->dragging) {
            UpdateFromMouse(hwnd, *state, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            state->dragging = false;
            ReleaseCapture();
            NotifyParent(hwnd, TB_THUMBPOSITION);
            NotifyParent(hwnd, TB_ENDTRACK);
        }
        return 0;
    case WM_CAPTURECHANGED:
        if (state != nullptr && state->dragging) {
            state->dragging = false;
            NotifyParent(hwnd, TB_ENDTRACK);
        }
        return 0;
    case WM_MOUSEWHEEL:
        if (state != nullptr && IsWindowEnabled(hwnd)) {
            const int delta = GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? state->lineSize : -state->lineSize;
            SetPosition(hwnd, *state, state->position + delta, true);
            NotifyParent(hwnd, TB_ENDTRACK);
        }
        return 0;
    case WM_KEYDOWN:
        if (state != nullptr && IsWindowEnabled(hwnd)) {
            int next = state->position;
            switch (wParam) {
            case VK_LEFT: case VK_DOWN: next -= state->lineSize; break;
            case VK_RIGHT: case VK_UP: next += state->lineSize; break;
            case VK_PRIOR: next += state->pageSize; break;
            case VK_NEXT: next -= state->pageSize; break;
            case VK_HOME: next = state->minimum; break;
            case VK_END: next = state->maximum; break;
            default: return 0;
            }
            SetPosition(hwnd, *state, next, true);
            NotifyParent(hwnd, TB_ENDTRACK);
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

HWND CreateSliderWithMode(HWND parent, int id, HINSTANCE instance, INT_PTR mode) {
    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    windowClass.lpfnWndProc = SliderProcedure;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.lpszClassName = SliderClassName;
    if (RegisterClassExW(&windowClass) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return nullptr;
    }
    return CreateWindowExW(0, SliderClassName, nullptr,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS,
        0, 0, 10, 10, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance,
        reinterpret_cast<LPVOID>(mode));
}

} // namespace

HWND CreateSliderControl(HWND parent, int id, HINSTANCE instance, bool volumeSlider) {
    return CreateSliderWithMode(parent, id, instance, volumeSlider ? 1 : 0);
}

HWND CreateEqualizerSliderControl(HWND parent, int id, HINSTANCE instance) {
    return CreateSliderWithMode(parent, id, instance, 2);
}

void SetSliderColors(HWND slider, const SliderColors* colors) {
    SliderState* state = State(slider);
    if (state == nullptr) {
        return;
    }
    if (colors != nullptr) {
        state->colors = *colors;
        state->hasColors = true;
    } else {
        state->hasColors = false;
    }
    InvalidateRect(slider, nullptr, FALSE);
}

void SetSliderSpectrum(HWND slider, const float* levels, const float* peaks, int count) {
    SliderState* state = State(slider);
    if (state == nullptr || levels == nullptr) {
        return;
    }
    const int bands = std::clamp(count, 0, SliderSpectrumBands);
    float level = 0.0f;
    for (int i = 0; i < bands; ++i) {
        state->levels[i] = std::isfinite(levels[i])
            ? std::clamp(levels[i], 0.0f, 1.0f) : 0.0f;
        state->peaks[i] = peaks != nullptr && std::isfinite(peaks[i])
            ? std::clamp(peaks[i], 0.0f, 1.0f) : 0.0f;
        level = std::max(level, state->levels[i]);
    }
    // 平滑跟随：起势柔和、回落慢一点，像频谱那样自然，不要生硬跳动。
    state->energy += (level - state->energy) * (level > state->energy ? 0.45f : 0.12f);
    state->levelCount = bands;
    InvalidateRect(slider, nullptr, FALSE);
}

} // namespace ui
