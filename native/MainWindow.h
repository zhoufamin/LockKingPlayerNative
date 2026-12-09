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
#include "MediaEnginePlayer.h"
#include "MediaLibrary.h"
#include "Playlist.h"
#include "SettingsDialog.h"
#include "SettingsStore.h"
#include "SkinManager.h"

namespace lockking {

class MetadataWorker;
class UpdateChecker;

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
    void RestoreFromTray();
    void RemoveTrayIcon();
    void DestroyPanelWindows();
    void ToggleMiniMode(bool saveSettings = true);
    void ShowLogoMenu();
    void UpdateSpectrum();
    void DrawSpectrumVariant(HDC dc, const RECT& area, bool usingSkin);
    void DrawSpectrumBars(HDC dc, const RECT& area);
    void DrawClassicPillars(HDC dc, const RECT& area, bool usingSkin);
    void DrawOscilloscope(HDC dc, const RECT& area);
    void EnsureVisualBuffer(HDC dc, int width, int height);
    void ReleaseVisualBuffer();
    void RecreateFonts();
    void DeleteFonts();
    void Layout();
    void LayoutSkin();
    void Paint();
    void PaintSkinMainContent(HDC dc);
    void DrawButton(const DRAWITEMSTRUCT& item);
    bool DrawFunctionIcon(HDC dc, const RECT& rect, UINT id, COLORREF color);
    void DrawListItem(const DRAWITEMSTRUCT& item) const;
    void UpdateTransportState();
    void RefreshPlaylist(bool selectCurrent = false);
    void UpdateTrackDurations();
    void LoadLyrics(const AudioTrack* track);
    void UpdateLyrics(double position);
    void ResetPlaybackDisplay();
    void UpdateProgress();
    void RememberMiniLyricsLayout();
    void SaveSettings();

    void ShowSettingsDialog();
    void TogglePlaylistSearch();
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
    Playlist playlist_;
    Playlist playbackQueue_;
    std::unique_ptr<MetadataWorker> metadataWorker_;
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
};

} // namespace lockking
