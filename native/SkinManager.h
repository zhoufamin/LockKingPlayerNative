#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>
#include <windows.h>

namespace lockking {

class SkinManager {
public:
    // 皮肤主题色，供绘制文字、频谱和状态区域时使用。
    struct Palette {
        COLORREF accent = RGB(0, 196, 128);
        COLORREF accentDim = RGB(0, 118, 92);
        COLORREF text = RGB(224, 244, 255);
        COLORREF muted = RGB(127, 178, 204);
        COLORREF border = RGB(39, 120, 172);
        COLORREF background = RGB(5, 21, 38);
        COLORREF screen = RGB(3, 8, 9);
        COLORREF titleTop = RGB(39, 120, 172);
        COLORREF titleBottom = RGB(16, 61, 96);
        COLORREF bodyTop = RGB(22, 68, 105);
        COLORREF bodyBottom = RGB(5, 21, 38);
    };

    struct SkinInfo {
        // id 为 skins 目录名；经典界面使用固定标识。
        std::wstring id;
        // 设置界面显示的皮肤名称，来自 skin.ini 的 Name 项。
        std::wstring name;
        // 皮肤资源目录；经典界面为空。
        std::wstring directory;
    };

    // 界面款式：决定主窗口尺寸与控件排布（经典横版 / 宽屏 / 竖版 / 紧凑横条）。
    enum class Layout { Classic = 0, Wide = 1, Vertical = 2, Compact = 3 };

    SkinManager() = default;
    ~SkinManager();
    SkinManager(const SkinManager&) = delete;
    SkinManager& operator=(const SkinManager&) = delete;

    static const wchar_t* ClassicSkinId();
    // 把 skin.ini 的 Layout 文本解析为款式，未知值回退 Classic。
    static Layout ParseLayout(const std::wstring& text);
    // 皮肤根目录：安装目录（或绿色版 exe 目录）下的 skins。
    static std::wstring SkinsDirectory();
    // 枚举可用皮肤，第一项始终为“经典界面”（无皮肤）。
    static std::vector<SkinInfo> AvailableSkins();

    // directory 为空或等于经典界面标识时卸载皮肤，回到经典界面。
    bool Load(const std::wstring& directory);
    // 仅加载按钮图标位图，不加载背景皮肤，也不改变 IsLoaded()。
    // 用于经典界面复用其他皮肤的同款圆角按钮图标。
    bool LoadIconsOnly(const std::wstring& directory);
    bool HasIcon(const wchar_t* name) const;
    bool IsLoaded() const;
    const std::wstring& CurrentDirectory() const noexcept;
    const Palette& CurrentPalette() const noexcept;
    Layout CurrentLayout() const noexcept;
    bool DrawBackground(const wchar_t* name, HDC dc, const RECT& target) const;
    bool DrawRegion(const wchar_t* name, HDC dc, const RECT& target, const RECT& source) const;
    bool DrawFrame(const wchar_t* name, HDC dc, const RECT& target, int frame,
        int frameWidth = 0, bool transparent = true) const;

private:
    // 一张已加载的皮肤位图。独占 HBITMAP，析构时自动释放，
    // 这样加载失败、换肤、卸载各条路径都不会遗漏 DeleteObject。
    struct Image {
        HBITMAP handle = nullptr;
        int width = 0;
        int height = 0;
        bool hasAlpha = false;

        Image() = default;
        Image(HBITMAP bitmap, int imageWidth, int imageHeight, bool alpha);
        ~Image();
        Image(const Image&) = delete;
        Image& operator=(const Image&) = delete;
        Image(Image&& other) noexcept;
        Image& operator=(Image&& other) noexcept;

        void Reset() noexcept;
    };

    void Unload();
    // 读取一张皮肤位图：32 位带 alpha 的 BMP 走自解析，其余交给 LoadImage。
    static bool LoadImageFile(const std::filesystem::path& file, Image& image);
    // 按清单批量读取位图并放入 output；单张失败只跳过该张。
    static void LoadImageGroup(const std::filesystem::path& directory, const wchar_t* const* names,
        std::size_t count, std::map<std::wstring, Image>& output);
    // 把皮肤目录解析为绝对路径，相对路径按皮肤根目录补全；返回空表示无法解析。
    static std::filesystem::path ResolveDirectory(const std::wstring& directory);
    const Image* Find(const wchar_t* name) const;

    std::map<std::wstring, Image> images_;
    std::wstring currentDirectory_;
    Palette palette_;
    Layout layout_ = Layout::Classic;
};

} // namespace lockking
