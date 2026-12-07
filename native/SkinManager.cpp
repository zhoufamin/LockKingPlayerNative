#include "SkinManager.h"

#include <filesystem>

#include "CoreApi.h"

namespace lockking {

SkinManager::~SkinManager() {
    Unload();
}

void SkinManager::Unload() {
    for (auto& entry : images_) {
        if (entry.second.handle != nullptr) {
            DeleteObject(entry.second.handle);
        }
    }
    images_.clear();
}

bool SkinManager::Load() {
    Unload();
    wchar_t modulePath[MAX_PATH]{};
    if (GetModuleFileNameW(AppInstance(), modulePath, MAX_PATH) == 0) {
        return false;
    }
    const std::filesystem::path directory = std::filesystem::path(modulePath).parent_path() /
        L"sw- Skin(浅蓝+黑绿)";
    const auto load = [this, &directory](const wchar_t* name, const wchar_t* relativeFile) {
        const std::filesystem::path file = directory / relativeFile;
        HBITMAP bitmap = static_cast<HBITMAP>(LoadImageW(nullptr, file.c_str(), IMAGE_BITMAP,
            0, 0, LR_LOADFROMFILE | LR_CREATEDIBSECTION));
        if (bitmap == nullptr) {
            return;
        }
        BITMAP info{};
        GetObjectW(bitmap, sizeof(info), &info);
        images_[name] = Image{ bitmap, info.bmWidth, info.bmHeight };
    };
    const wchar_t* names[] = {
        L"player_skin", L"mini_skin", L"play", L"pause", L"stop", L"prev", L"next", L"mute", L"open",
        L"browser", L"lyric", L"equalizer", L"playlist", L"minimize", L"minimode", L"exit", L"number",
        L"mini_play", L"mini_pause", L"mini_stop", L"mini_prev", L"mini_next", L"mini_mute",
        L"mini_minimize", L"mini_normal", L"mini_exit", L"mini_lyric", L"progress_thumb", L"volume_thumb",
        L"progress_fill", L"volume_fill", L"playlist_skin", L"equalizer_skin", L"lyric_skin",
        L"playlist_toolbar", L"playlist_toolbar_hot", L"eq_thumb", L"eq_enabled", L"eq_profile", L"eq_reset",
        L"ontop", L"desklrc"
    };
    for (const wchar_t* name : names) {
        load(name, (std::wstring(name) + L".bmp").c_str());
    }
    load(L"eq_slider", L"eq_slider.bmp");
    load(L"balance", L"eq_balance.bmp");
    load(L"scrollbar", L"scrollbar_bar.bmp");
    return IsLoaded();
}

bool SkinManager::IsLoaded() const {
    return Find(L"player_skin") != nullptr && Find(L"mini_skin") != nullptr;
}

const SkinManager::Image* SkinManager::Find(const wchar_t* name) const {
    const auto found = images_.find(name);
    return found == images_.end() ? nullptr : &found->second;
}

bool SkinManager::DrawBackground(const wchar_t* name, HDC dc, const RECT& target) const {
    const Image* image = Find(name);
    if (image == nullptr || target.right <= target.left || target.bottom <= target.top) {
        return false;
    }
    HDC memory = CreateCompatibleDC(dc);
    if (memory == nullptr) {
        return false;
    }
    const HGDIOBJ old = SelectObject(memory, image->handle);
    SetStretchBltMode(dc, COLORONCOLOR);
    const BOOL result = StretchBlt(dc, target.left, target.top, target.right - target.left,
        target.bottom - target.top, memory, 0, 0, image->width, image->height, SRCCOPY);
    SelectObject(memory, old);
    DeleteDC(memory);
    return result != FALSE;
}

bool SkinManager::DrawRegion(const wchar_t* name, HDC dc, const RECT& target, const RECT& source) const {
    const Image* image = Find(name);
    if (image == nullptr || target.right <= target.left || target.bottom <= target.top) {
        return false;
    }
    HDC memory = CreateCompatibleDC(dc);
    if (memory == nullptr) {
        return false;
    }
    const HGDIOBJ old = SelectObject(memory, image->handle);
    SetStretchBltMode(dc, COLORONCOLOR);
    const BOOL result = StretchBlt(dc, target.left, target.top, target.right - target.left,
        target.bottom - target.top, memory, source.left, source.top,
        source.right - source.left, source.bottom - source.top, SRCCOPY);
    SelectObject(memory, old);
    DeleteDC(memory);
    return result != FALSE;
}

bool SkinManager::DrawFrame(const wchar_t* name, HDC dc, const RECT& target, int frame,
    int frameWidth, bool transparent) const {
    const Image* image = Find(name);
    if (image == nullptr || target.right <= target.left || target.bottom <= target.top) {
        return false;
    }
    if (frameWidth <= 0) {
        frameWidth = image->width / 4;
    }
    if (frameWidth <= 0 || (frame + 1) * frameWidth > image->width) {
        return false;
    }
    HDC memory = CreateCompatibleDC(dc);
    if (memory == nullptr) {
        return false;
    }
    const HGDIOBJ old = SelectObject(memory, image->handle);
    SetStretchBltMode(dc, COLORONCOLOR);
    BOOL result = FALSE;
    if (transparent) {
        result = TransparentBlt(dc, target.left, target.top, target.right - target.left,
            target.bottom - target.top, memory, frame * frameWidth, 0, frameWidth, image->height,
            RGB(255, 0, 255));
    } else {
        result = StretchBlt(dc, target.left, target.top, target.right - target.left,
            target.bottom - target.top, memory, frame * frameWidth, 0, frameWidth, image->height, SRCCOPY);
    }
    SelectObject(memory, old);
    DeleteDC(memory);
    return result != FALSE;
}

} // namespace lockking
