#pragma once

#include <map>
#include <string>
#include <windows.h>

namespace lockking {

class SkinManager {
public:
    SkinManager() = default;
    ~SkinManager();
    SkinManager(const SkinManager&) = delete;
    SkinManager& operator=(const SkinManager&) = delete;

    bool Load();
    bool IsLoaded() const;
    bool DrawBackground(const wchar_t* name, HDC dc, const RECT& target) const;
    bool DrawRegion(const wchar_t* name, HDC dc, const RECT& target, const RECT& source) const;
    bool DrawFrame(const wchar_t* name, HDC dc, const RECT& target, int frame,
        int frameWidth = 0, bool transparent = true) const;

private:
    struct Image {
        HBITMAP handle = nullptr;
        int width = 0;
        int height = 0;
    };

    void Unload();
    const Image* Find(const wchar_t* name) const;

    std::map<std::wstring, Image> images_;
};

} // namespace lockking
