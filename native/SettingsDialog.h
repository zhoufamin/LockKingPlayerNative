#pragma once

#include <cstddef>
#include <windows.h>

#include "SettingsStore.h"
#include "SkinManager.h"

namespace lockking {

// MainWindow 实现此接口，设置窗口通过它读取/应用设置，避免循环依赖。
class SettingsHost {
public:
    virtual ~SettingsHost() = default;
    virtual AppSettings& MutableSettings() = 0;
    virtual const AppSettings& Settings() const = 0;
    virtual std::size_t MediaLibraryTrackCount() const = 0;
    virtual void ApplyMediaLibrary() = 0;
    virtual void AddMediaLibraryToPlaylist() = 0;
    virtual void ApplyDesktopLyrics() = 0;
    virtual void ApplyLyricsAutoFit() = 0;
    virtual void ApplyFullscreen() = 0;
    // 面板 / 桌面 / 全屏歌词字号调整后调用。
    virtual void ApplyLyricsFonts() {}
    // 三种歌词颜色调整后调用。
    virtual void ApplyLyricsColors() {}
    // 切换皮肤后立即重绘主窗口与各面板。
    virtual bool ApplySkin(const std::wstring& /*skinName*/) { return false; }
    // 设置窗口读取当前皮肤状态，使 F12 面板也跟随换肤。
    virtual bool IsSkinActive() const { return false; }
    virtual SkinManager::Palette SkinPalette() const { return {}; }
    virtual void SaveSettingsNow() = 0;
    // “工具”页动作：打开格式转换对话框 / 关联音视频文件。
    virtual void OpenConvertDialog() {}
    virtual void OpenFileAssociation() {}
    // 恢复全部默认设置，保留播放列表与媒体库目录。
    virtual void ApplyAllDefaults() {}
    // 设置窗口打开/关闭时通知宿主，便于后台刷新时回写文件数等状态。
    virtual void SetSettingsDialog(HWND dialog) = 0;
};

void ShowSettingsDialog(HINSTANCE instance, HWND parent, SettingsHost* host);

// 媒体库后台刷新后，若设置窗口仍打开，刷新媒体库页的文件数显示。
void RefreshSettingsDialogMediaCount(HWND dialog);

} // namespace lockking
