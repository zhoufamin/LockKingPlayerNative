#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "LrcReader.h"
#include "LyricsWindows.h"
#include "OnlineLyrics.h"
#include "MediaEnginePlayer.h"
#include "MediaLibrary.h"
#include "Playlist.h"
#include "SettingsDialog.h"
#include "SettingsStore.h"
#include "SkinManager.h"

namespace lockking {

class MetadataWorker;
class OnlineLyricsWorker;
class UpdateChecker;

// 皮肤界面款式布局规格：以 96 DPI 逻辑像素描述窗口尺寸与各控件位置。
// 每种款式给出一套不同的坐标表，实现窗口造型/控件重排的真正差异。
struct SkinLayoutSpec {
    int width = 270;
    int height = 168;
    int miniWidth = 200;
    int miniHeight = 25;
    int titleHeight = 24;
    RECT brand{};
    RECT screen{};
    RECT info{};
    RECT visual{};
    RECT timeArea{};   // right = 数字右边界，top/bottom = 数字上下沿
    RECT remaining{};
    RECT status{};
    RECT addFolder{};
    RECT lyrics{};
    RECT equalizer{};
    RECT list{};
    RECT minimize{};
    RECT miniMode{};
    RECT close{};
    RECT seek{};
    RECT play{};
    RECT stop{};
    RECT prev{};
    RECT next{};
    RECT mute{};
    RECT volume{};
    // 迷你模式
    RECT mPlay{};
    RECT mStop{};
    RECT mPrev{};
    RECT mNext{};
    RECT mMute{};
    RECT mMinimize{};      // 绘制图标
    RECT mClose{};         // 绘制图标
    RECT mMiniButton{};    // 控件
    RECT mLyricsButton{};  // 控件
    RECT mVisual{};
};

class MainWindow : public SettingsHost {
public:
    MainWindow();
    ~MainWindow();

    bool Create(HINSTANCE instance);
    bool PreTranslateMessage(MSG& message);
    void ShowInitialPanels();
    void OpenFiles(const std::vector<std::wstring>& paths);
    HWND Handle() const { return hwnd_; }

private:
    enum class PanelKind { Lyrics = 0, Playlist = 1, Equalizer = 2 };

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK PanelProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT message, WPARAM wParam, LPARAM lParam);
    bool SetHandCursorForClickableArea(HWND source);

    bool CreateControls();
    bool CreatePanelWindows();
    HWND PanelHandle(PanelKind kind) const;
    void TogglePanel(PanelKind kind);
    void ShowPanel(PanelKind kind, bool show);
    void UpdatePanelAttachment(PanelKind kind, const RECT& bounds);
    void MoveAttachedPanels(const RECT* proposedMainBounds = nullptr);
    void LayoutPanel(HWND panel);
    int PlaylistVisibleCount() const;
    int PlaylistMaxTopIndex() const;
    int PlaylistHeaderHeight() const;
    RECT PlaylistListRect() const;
    RECT PlaylistHeaderRect() const;
    std::vector<RECT> PlaylistColumnRects() const;
    int PlaylistColumnAt(POINT panelPoint) const;
    void DrawPlaylistHeader(HDC dc, const RECT& client) const;
    void SortPlaylistColumn(int column);
    RECT PlaylistScrollTrack() const;
    RECT PlaylistScrollThumb() const;
    void SetPlaylistTopIndex(int topIndex);
    void PaintPanel(HWND panel);
    void LayoutEqualizer();
    void UpdateEqualizerControls();
    void UpdateEqualizerFromSlider(int band);
    void ApplyEqualizerPreset(int index);
    void UpdatePlaylistWindowTitle();
    void SaveCurrentPlaylist();
    void SwitchPlaylist(int index);
    void CreatePlaylist();
    void DeletePlaylist(int index);
    void RenamePlaylist(int index);
    void ApplyTopmost();
    void MinimizeToTray();
    bool AddTrayIcon();
    void RestoreFromTray();
    void RemoveTrayIcon();
    void DestroyPanelWindows();
    void ToggleMiniMode(bool saveSettings = true);
    // 屏幕坐标为空时从标题栏图标下方弹出。
    void ShowLogoMenu(POINT* screenPoint = nullptr);
    // 歌词菜单（编辑/搜索歌词、卡拉OK、桌面/全屏歌词）；面板与迷你歌词条共用。
    void ShowLyricsContextMenu(POINT screen);
    void UpdateSpectrum();
    void DrawSpectrumVariant(HDC dc, const RECT& area, bool usingSkin);
    void DrawIdleVisual(HDC dc, const RECT& area, const SkinManager::Palette& palette);
    void DrawSpectrumBars(HDC dc, const RECT& area);
    void DrawClassicPillars(HDC dc, const RECT& area, bool usingSkin);
    void DrawOscilloscope(HDC dc, const RECT& area);
    void EnsureVisualBuffer(HDC dc, int width, int height);
    void ReleaseVisualBuffer();
    void RecreateFonts();
    void DeleteFonts();
    void Layout();
    void LayoutSkin();
    // 当前皮肤款式对应的布局规格；经典界面返回默认经典横版规格。
    SkinLayoutSpec CurrentSkinLayout() const;
    // 皮肤款式的逻辑窗口尺寸（迷你/正常）。
    void SkinWindowSize(int& width, int& height) const;
    void Paint();
    bool PaintSliderBackground(HWND parent, HDC target, HWND slider);
    void PaintSkinMainContent(HDC dc);
    void DrawButton(const DRAWITEMSTRUCT& item);
    bool PaintButtonSkinBackground(HDC dc, HWND button, const RECT& target);
    bool DrawFunctionIcon(HDC dc, const RECT& rect, UINT id, COLORREF color);
    void DrawListItem(const DRAWITEMSTRUCT& item) const;
    void UpdateTransportState();
    void UpdateSliderColors();
    void RefreshPlaylist(bool selectCurrent = false);
    void UpdateTrackDurations();
    void LoadLyrics(const AudioTrack* track);
    void RequestOnlineLyrics(const AudioTrack& track);
    void UpdateLyrics(double position);
    // 手动搜索歌词：弹出关键字输入与候选列表，选中后下载并替换当前歌词。
    void OpenLyricsSearchDialog();
    void CloseLyricsSearchDialog();
    void StartLyricsSearch();
    void ApplyLyricsSearchSelection();
    // 当前候选没有歌词时，自动尝试列表中的下一首。
    void TryNextLyricsCandidate();
    static INT_PTR CALLBACK LyricsSearchDialogProc(HWND dialog, UINT message, WPARAM wParam,
        LPARAM lParam);
    void ResetPlaybackDisplay();
    void UpdateProgress();
    void RememberMiniLyricsLayout();
    void SaveSettings();

    void ShowSettingsDialog();
    void TogglePlaylistSearch();
    void ImportPlaylistDialog();
    void ExportPlaylistDialog();
    void FocusCurrentTrack();
    void OpenPlaylistSearchPopup();
    void ClosePlaylistSearchPopup();
    static INT_PTR CALLBACK SearchDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam);
    void ToggleDesktopLyrics();
    void ToggleFullscreenLyrics();
    void AutoFitLyricsPanel();
    void SyncLyricsWindows();
    // 当前行的卡拉OK扫光进度（0~1）；未启用或没有时间标签时返回 -1。
    double CurrentKaraokeProgress() const;
    void SyncFullscreenLyrics();

    AppSettings& MutableSettings() override;
    const AppSettings& Settings() const override;
    std::size_t MediaLibraryTrackCount() const override;
    void ApplyMediaLibrary() override;
    void AddMediaLibraryToPlaylist() override;
    void ApplyDesktopLyrics() override;
    void ApplyLyricsAutoFit() override;
    void ApplyFullscreen() override;
    void ApplyLyricsFonts() override;
    void ApplyLyricsColors() override;
    bool ApplySkin(const std::wstring& skinName) override;
    bool IsSkinActive() const override;
    SkinManager::Palette SkinPalette() const override;
    // 恢复全部默认设置，保留播放列表与媒体库目录。
    void ApplyAllDefaults() override;
    // 统一应用三种歌词的字号与颜色（含三色渐变），供各 Apply* 方法复用。
    void ApplyLyricAppearance();
    void SaveSettingsNow() override;
    void SetSettingsDialog(HWND dialog) override;
    void OpenConvertDialog() override;
    void OpenFileAssociation() override;

    void PlayTrack(const AudioTrack& track, bool resetQueue = true);
    void TogglePlayback();
    void PlayNext();
    void PlayPrevious();
    void StopPlayback(const std::wstring& status = L"播放已停止");
    // 播放声音淡入淡出。
    enum class PendingFadeAction { None, Pause, Stop };
    void BeginFadeIn();
    bool BeginFadeOut(PendingFadeAction action);
    void UpdateFade();
    void ApplyAudioVolume();
    void HandleMediaEvents();
    void HandlePlaybackEnded();
    void HandlePlaybackError(const std::wstring& error);

    void AddFilesDialog();
    void SyncMediaLibraryToPlaylist();
    void AddFolderDialog();
    void AssociateMediaFiles();
    int AddAudioFiles(const std::vector<std::wstring>& paths);
    void RemoveSelected();
    void ClearPlaylist();
    void SortByName();
    void SortByPath();
    std::vector<std::uint64_t> SelectedIds() const;
    void SelectAllPlaylist();
    void ShowPlaylistMenu(POINT screenPoint);
    void ShowConvertDialog();
    void UpdatePlaylistTooltip(int item);
    void ShowPlaylistTooltip(int item);
    void PositionTrackTooltip(const RECT& targetScreen);
    void UpdateTitleTooltip(const POINT& clientPoint);
    void ShowTitleTooltip();
    void HideTitleTooltip();
    void UpdatePlaylistAddTooltipRect();
    void ExecutePlaylistCommand(int command);
    void OnPlaylistSearchChanged();
    void RemoveMissingEntries();
    void RemoveDuplicateEntries();
    // 歌词窗口内嵌编辑：在歌词面板中打开/保存/取消编辑当前歌曲的 LRC。
    void ToggleLyricsEditor();
    void SaveLyricsEditor();
    void CloseLyricsEditor(bool save);
    // 歌词编辑器工具栏：返回 / 保存 / 插入时间标签 / 快退 / 播放暂停 / 快进。
    std::array<RECT, 6> LyricsEditorButtonRects() const;
    void InsertLyricsTimeTag();
    void SeekBySeconds(double delta);
    static LRESULT CALLBACK LyricsEditorProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

    void UpdateSeekPreview();
    void CommitSeek();
    void UpdateVolumeFromSlider();
    void ShowError(const std::wstring& message);

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND pinButton_ = nullptr;
    HWND logoButton_ = nullptr;
    HWND miniButton_ = nullptr;
    HWND minimizeButton_ = nullptr;
    HWND closeButton_ = nullptr;
    HWND addFilesButton_ = nullptr;
    HWND addFolderButton_ = nullptr;
    HWND removeButton_ = nullptr;
    HWND clearButton_ = nullptr;
    HWND modeCombo_ = nullptr;
    HWND lyricsButton_ = nullptr;
    HWND listButton_ = nullptr;
    HWND equalizerButton_ = nullptr;
    HWND playlistBox_ = nullptr;
    HWND searchCombo_ = nullptr;
    HWND lyricsWindow_ = nullptr;
    HWND playlistWindow_ = nullptr;
    HWND equalizerWindow_ = nullptr;
    HWND searchDialog_ = nullptr;
    HWND equalizerEnabledButton_ = nullptr;
    HWND equalizerResetButton_ = nullptr;
    HWND equalizerPresetCombo_ = nullptr;
    std::array<HWND, 10> equalizerSliders_{};
    HWND seekSlider_ = nullptr;
    HWND previousButton_ = nullptr;
    HWND playButton_ = nullptr;
    HWND stopButton_ = nullptr;
    HWND nextButton_ = nullptr;
    HWND volumeSlider_ = nullptr;
    HWND muteButton_ = nullptr;
    HWND tooltip_ = nullptr;
    HICON icon_ = nullptr;

    UINT dpi_ = 96;
    HFONT normalFont_ = nullptr;
    HFONT boldFont_ = nullptr;
    HFONT titleFont_ = nullptr;
    HFONT timeFont_ = nullptr;
    HFONT lyricFont_ = nullptr;
    // 非当前行歌词按与当前行的距离逐级缩小：邻近 80%，更远 65%。
    HFONT lyricSideFont_ = nullptr;
    HFONT lyricSideFarFont_ = nullptr;
    HFONT smallFont_ = nullptr;
    HFONT monoFont_ = nullptr;

    RECT titleRect_{};
    RECT minimizeIconRect_{};
    RECT closeIconRect_{};
    RECT screenRect_{};
    RECT bottomRect_{};
    RECT normalWindowRect_{};
    SavedWindowBounds lyricsBeforeMini_{};

    SkinManager skin_;
    // 经典界面复用的按钮图标（与其他皮肤同款圆角图标，仅图标不含背景）。
    SkinManager classicIcons_;
    Playlist playlist_;
    Playlist playbackQueue_;
    std::unique_ptr<MetadataWorker> metadataWorker_;
    std::unique_ptr<OnlineLyricsWorker> onlineLyricsWorker_;
    std::unique_ptr<UpdateChecker> updateChecker_;
    std::unordered_map<std::wstring, MediaMetadata> metadataCache_;
    std::vector<LrcLine> lyrics_;
    SettingsStore settingsStore_;
    AppSettings settings_;
    std::unique_ptr<MediaEnginePlayer> audio_;
    MediaLibrary mediaLibrary_;
    std::unique_ptr<DesktopLyricsWindow> desktopLyrics_;
    std::unique_ptr<FullscreenLyricsWindow> fullscreenLyrics_;
    HWND settingsDialog_ = nullptr;

    std::wstring statusText_ = L"未播放";
    std::wstring playlistSearch_;
    std::vector<std::wstring> searchHistory_;
    std::wstring previousLyric_;
    std::wstring currentLyric_ = L"添加本地音乐，开始聆听";
    std::wstring nextLyric_ = L"支持 MP3 / WAV / FLAC / WMA / M4A / AAC";
    std::wstring tooltipText_;
    double positionSeconds_ = 0.0;
    double durationSeconds_ = 0.0;
    int lastLyricIndex_ = -2;
    std::array<float, MediaEnginePlayer::SpectrumBandCount> spectrum_{};
    bool spectrumSliderActive_ = false;
    std::array<bool, 3> panelsBeforeMini_{};
    std::array<bool, 3> panelsBeforeTray_{};
    std::array<bool, 3> panelAttached_{};
    std::array<POINT, 3> panelOffsets_{};
    bool movingAttachedPanels_ = false;
    bool panelMoving_ = false;
    bool playlistScrollDragging_ = false;
    int playlistScrollGrabOffset_ = 0;
    bool playlistDragPending_ = false;
    bool playlistDragActive_ = false;
    POINT playlistDragOrigin_{};
    int playlistDragHoverIndex_ = -1;
    std::vector<std::uint64_t> playlistDragIds_;
    int playlistPaintedTop_ = -1;
    int currentPlaylistIndex_ = 0;
    // 默认显示第一版的立柱频谱。
    int visualMode_ = 0;

    // 视觉效果状态：峰值保持、示波残影、星空动画时间与像素缓冲区。
    static constexpr int ScopePointCount = 128;
    static constexpr int ScopeTraceCount = 6;
    std::array<float, MediaEnginePlayer::SpectrumBandCount> spectrumPeaks_{};
    std::array<std::array<float, ScopePointCount>, ScopeTraceCount> scopeTraces_{};
    int scopeTraceNext_ = 0;
    int scopeTraceCount_ = 0;
    float visualTime_ = 0.0f;
    HDC visualDc_ = nullptr;
    HBITMAP visualBitmap_ = nullptr;
    HGDIOBJ visualOldBitmap_ = nullptr;
    void* visualBits_ = nullptr;
    int visualWidth_ = 0;
    int visualHeight_ = 0;
    bool seeking_ = false;
    bool miniMode_ = false;
    bool hasNormalWindowRect_ = false;
    bool hasLyricsBeforeMini_ = false;
    bool miniLyricsLayoutActive_ = false;
    bool minimizedToTray_ = false;
    bool trayIconVisible_ = false;
    bool playlistMouseTracking_ = false;
    bool playlistSearchActive_ = false;
    bool trackTooltipActive_ = false;
    int hoveredPlaylistItem_ = -1;
    int tooltipPlaylistItem_ = -1;
    int pendingTrackTooltipItem_ = -1;
    bool titleTipTracking_ = false;
    UINT titleTipPending_ = 0;
    UINT titleTipActive_ = 0;
    bool closing_ = false;
    bool firstRun_ = false;
    bool settingsSavedOnClose_ = false;
    bool updatePromptShown_ = false;

    // 淡入淡出：fadeGain_ 为音量倍率，方向 1 淡入 / -1 淡出 / 0 无。
    float fadeGain_ = 1.0f;
    int fadeDirection_ = 0;
    double fadeElapsed_ = 0.0;
    PendingFadeAction pendingFadeAction_ = PendingFadeAction::None;
    std::wstring pendingFadeStatus_;

    // 歌词窗口内嵌编辑器。
    HWND lyricsEditor_ = nullptr;
    std::wstring lyricsEditorPath_;

    // 手动搜索歌词窗口与最近一次候选结果。
    HWND lyricsSearchDialog_ = nullptr;
    HWND lyricsSearchEdit_ = nullptr;
    HWND lyricsSearchList_ = nullptr;
    // 候选按与当前歌曲的匹配度排序，第一项即最匹配结果。
    std::vector<OnlineLyricsCandidate> lyricsSearchCandidates_;
    std::wstring lyricsSearchQuery_;
    // 正在尝试的候选下标，以及本次已自动跳过的数量。
    int lyricsSearchAttemptIndex_ = -1;
    int lyricsSearchAutoSkip_ = 0;
};

} // namespace lockking
