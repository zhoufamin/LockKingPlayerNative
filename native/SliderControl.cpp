#include "SliderControl.h"
#include "Ui.h"
#include <windowsx.h>
#include <commctrl.h>
#include <algorithm>

namespace lockking::ui {
namespace {

constexpr wchar_t SliderClassName[] = L"LockKingNativeSlider";
constexpr COLORREF SliderBackground = RGB(7, 30, 52);

struct SliderState {
    int minimum = 0;
    int maximum = 100;
    int position = 0;
    int pageSize = 10;
    int lineSize = 1;
    bool volume = false;
    bool vertical = false;
    bool dragging = false;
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
    SelectClipRgn(dc, shape);
    FillGradient(dc, rect, start, end, vertical);
    SelectClipRgn(dc, nullptr);
    DeleteObject(shape);
}

void PaintSlider(HWND hwnd, const SliderState& state) {
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(hwnd, &paint);
    RECT client{};
    GetClientRect(hwnd, &client);
    const HBRUSH background = CreateSolidBrush(state.vertical ? RGB(5, 24, 43) : SliderBackground);
    FillRect(dc, &client, background);
    DeleteObject(background);

    const RECT thumb = ThumbRectangle(hwnd, state);
    const int radius = ThumbRadius(state);
    const bool enabled = IsWindowEnabled(hwnd) != FALSE;
    const COLORREF inactive = enabled ? RGB(52, 88, 113) : RGB(69, 80, 88);
    if (state.vertical) {
        const int centerX = client.right / 2;
        RECT track{ centerX - 2, radius, centerX + 2,
            std::max(radius, static_cast<int>(client.bottom) - radius) };
        FillRoundedRectangle(dc, track, inactive, inactive, 4, true);
    } else {
        const int centerY = client.bottom / 2;
        RECT track{ radius, centerY - 2, std::max(radius, static_cast<int>(client.right) - radius), centerY + 2 };
        FillRoundedRectangle(dc, track, inactive, inactive, 4, false);
        RECT active = track;
        active.right = std::max(active.left, (thumb.left + thumb.right) / 2);
        if (active.right > active.left) {
            FillRoundedRectangle(dc, active,
                enabled ? RGB(82, 202, 232) : RGB(120, 139, 150),
                enabled ? RGB(31, 139, 196) : RGB(96, 112, 122), 4, false);
        }
    }

    FillRoundedRectangle(dc, thumb,
        enabled ? RGB(105, 216, 244) : RGB(177, 189, 196),
        enabled ? RGB(34, 145, 205) : RGB(125, 139, 147), radius * 2, true);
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
        delete state;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    case WM_ERASEBKGND:
        return 1;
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

} // namespace ui
