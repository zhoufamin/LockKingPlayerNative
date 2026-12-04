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
#include "MediaEnginePlayer.h"
#include "Playlist.h"
#include "SettingsStore.h"
#include "SkinManager.h"

namespace lockking {

class MainWindow {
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
    void ToggleMiniMode();
    void ShowLogoMenu();
    void UpdateSpectrum();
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

    void PlayTrack(const AudioTrack& track, bool resetQueue = true);
    void TogglePlayback();
    void PlayNext();
    void PlayPrevious();
    void StopPlayback(const std::wstring& status = L"播放已停止");
    void HandleMediaEvents();
    void HandlePlaybackEnded();
    void HandlePlaybackError(const std::wstring& error);

    void AddFilesDialog();
    void AddFolderDialog();
    void AssociateMediaFiles();
    int AddAudioFiles(const std::vector<std::wstring>& paths);
    void RemoveSelected();
    void ClearPlaylist();
    void SortByName();
    void SortByPath();
    std::vector<std::uint64_t> SelectedIds() const;
    void ShowPlaylistMenu(POINT screenPoint);
    void UpdatePlaylistTooltip(int item);
    void ExecutePlaylistCommand(int command);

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
    HWND lyricsWindow_ = nullptr;
    HWND playlistWindow_ = nullptr;
    HWND equalizerWindow_ = nullptr;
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
    std::unordered_map<std::wstring, MediaMetadata> metadataCache_;
    std::vector<LrcLine> lyrics_;
    SettingsStore settingsStore_;
    AppSettings settings_;
    std::unique_ptr<MediaEnginePlayer> audio_;

    std::wstring statusText_ = L"未播放";
    std::wstring previousLyric_;
    std::wstring currentLyric_ = L"添加本地音乐，开始聆听";
    std::wstring nextLyric_ = L"支持 MP3 / WAV / FLAC / WMA / M4A / AAC";
    std::wstring tooltipText_;
    double positionSeconds_ = 0.0;
    double durationSeconds_ = 0.0;
    int lastLyricIndex_ = -2;
    std::array<float, 24> spectrum_{};
    std::array<bool, 3> panelsBeforeMini_{};
    std::array<bool, 3> panelsBeforeTray_{};
    std::array<bool, 3> panelAttached_{};
    std::array<POINT, 3> panelOffsets_{};
    bool movingAttachedPanels_ = false;
    bool playlistScrollDragging_ = false;
    int playlistScrollGrabOffset_ = 0;
    int playlistPaintedTop_ = -1;
    int currentPlaylistIndex_ = 0;
    bool seeking_ = false;
    bool miniMode_ = false;
    bool hasNormalWindowRect_ = false;
    bool hasLyricsBeforeMini_ = false;
    bool miniLyricsLayoutActive_ = false;
    bool minimizedToTray_ = false;
    bool trayIconVisible_ = false;
    bool playlistMouseTracking_ = false;
    bool trackTooltipActive_ = false;
    int hoveredPlaylistItem_ = -1;
    int tooltipPlaylistItem_ = -1;
    bool closing_ = false;
};

} // namespace lockking
