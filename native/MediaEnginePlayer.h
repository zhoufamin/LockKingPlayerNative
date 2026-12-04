#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace lockking {

enum class MediaEventType {
    StateChanged,
    Ended,
    Error,
};

struct MediaEvent {
    std::uint64_t session = 0;
    MediaEventType type = MediaEventType::StateChanged;
    std::wstring error;
};

struct MediaMetadata {
    std::wstring title;
    std::wstring artist;
    std::wstring album;
    double durationSeconds = 0.0;
};

class MediaEnginePlayer final {
public:
    static constexpr int EqualizerBandCount = 10;
    static constexpr int SpectrumBandCount = 24;

    static double QueryDuration(const std::wstring& path);
    static MediaMetadata QueryMetadata(const std::wstring& path);

    explicit MediaEnginePlayer(HWND eventWindow);
    ~MediaEnginePlayer();

    MediaEnginePlayer(const MediaEnginePlayer&) = delete;
    MediaEnginePlayer& operator=(const MediaEnginePlayer&) = delete;

    bool Play(const std::wstring& path, std::wstring& error);
    void Pause();
    void Resume();
    void Stop();
    void Seek(double seconds);
    void SetVolume(int volume);
    void SetMuted(bool muted);
    void Shutdown();

    bool IsLoaded() const;
    bool IsPlaying() const;
    bool IsPaused() const;
    double CurrentTime() const;
    double Duration() const;
    std::uint64_t SessionId() const;
    std::vector<MediaEvent> DrainEvents();

    void SetEqualizerEnabled(bool enabled);
    bool IsEqualizerEnabled() const;
    void SetEqualizerGain(int band, float gainDb);
    float GetEqualizerGain(int band) const;
    std::array<float, SpectrumBandCount> GetSpectrum() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lockking
