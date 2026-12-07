#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WINVER
#define WINVER _WIN32_WINNT
#endif

#include "MediaEnginePlayer.h"

#include <audioclient.h>
#include <avrt.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <propkey.h>
#include <propsys.h>
#include <propvarutil.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>

#pragma warning(push)
#pragma warning(disable: 4244 4245 4456 4457 4701 4702 4703)
#define STB_VORBIS_NO_STDIO
#include "stb_vorbis.c"
#pragma warning(pop)

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "avrt.lib")
#pragma comment(lib, "propsys.lib")
#pragma comment(lib, "shlwapi.lib")

namespace lockking {
namespace {

using Microsoft::WRL::ComPtr;

constexpr double HundredNanosecondsPerSecond = 10000000.0;
constexpr REFERENCE_TIME AudioBufferDuration = 500000;
constexpr UINT RenderWaitMilliseconds = 100;
constexpr std::size_t FftSize = 2048;
constexpr std::size_t SpectrumHopSize = FftSize / 2;
constexpr double Pi = 3.1415926535897932384626433832795;
constexpr DWORD FirstAudioStream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
constexpr DWORD AllStreams = static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS);
constexpr DWORD MediaSourceStream = static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE);

const std::array<float, MediaEnginePlayer::EqualizerBandCount> EqualizerFrequencies = {
    31.0f, 62.0f, 125.0f, 250.0f, 500.0f,
    1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f,
};

struct WorkerError {
    std::wstring message;
};

std::wstring FormatHResult(const wchar_t* operation, HRESULT result) {
    wchar_t number[32]{};
    swprintf_s(number, L"0x%08lX", static_cast<unsigned long>(result));
    return std::wstring(operation) + L"（HRESULT " + number + L"）";
}

void Check(HRESULT result, const wchar_t* operation) {
    if (FAILED(result)) {
        throw WorkerError{ FormatHResult(operation, result) };
    }
}

struct DeviceFormat {
    UINT32 sampleRate = 0;
    UINT16 channels = 0;
    DWORD channelMask = 0;
};

struct CoTaskFormatDeleter {
    void operator()(WAVEFORMATEX* format) const {
        CoTaskMemFree(format);
    }
};

DWORD DefaultChannelMask(UINT16 channels) {
    switch (channels) {
    case 1:
        return SPEAKER_FRONT_CENTER;
    case 2:
        return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    case 3:
        return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER;
    case 4:
        return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
    case 5:
        return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
            SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
    case 6:
        return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
            SPEAKER_LOW_FREQUENCY | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
    case 7:
        return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
            SPEAKER_LOW_FREQUENCY | SPEAKER_BACK_CENTER |
            SPEAKER_SIDE_LEFT | SPEAKER_SIDE_RIGHT;
    case 8:
        return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
            SPEAKER_LOW_FREQUENCY | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT |
            SPEAKER_SIDE_LEFT | SPEAKER_SIDE_RIGHT;
    default:
        return 0;
    }
}

bool PrepareDefaultDevice(DeviceFormat& output, std::wstring& error) {
    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT result = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
        IID_PPV_ARGS(enumerator.GetAddressOf()));
    if (FAILED(result)) {
        error = FormatHResult(L"无法创建音频设备枚举器", result);
        return false;
    }

    ComPtr<IMMDevice> device;
    result = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.GetAddressOf());
    if (FAILED(result)) {
        error = FormatHResult(L"找不到默认音频播放设备", result);
        return false;
    }

    ComPtr<IAudioClient> audioClient;
    result = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
        reinterpret_cast<void**>(audioClient.GetAddressOf()));
    if (FAILED(result)) {
        error = FormatHResult(L"无法打开默认音频播放设备", result);
        return false;
    }

    WAVEFORMATEX* rawMixFormat = nullptr;
    result = audioClient->GetMixFormat(&rawMixFormat);
    if (FAILED(result)) {
        error = FormatHResult(L"无法读取音频设备混音格式", result);
        return false;
    }
    std::unique_ptr<WAVEFORMATEX, CoTaskFormatDeleter> mixFormat(rawMixFormat);

    if (!mixFormat || mixFormat->nChannels == 0 || mixFormat->nSamplesPerSec == 0 ||
        mixFormat->nChannels > 64) {
        error = L"音频设备返回了不支持的混音格式";
        return false;
    }

    output.sampleRate = mixFormat->nSamplesPerSec;
    output.channels = mixFormat->nChannels;
    output.channelMask = 0;
    if (mixFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
        mixFormat->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        const auto* extensible = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mixFormat.get());
        output.channelMask = extensible->dwChannelMask;
    }
    if (output.channelMask == 0) {
        output.channelMask = DefaultChannelMask(output.channels);
    }
    return true;
}

struct Command {
    enum class Type {
        Pause,
        Resume,
        Seek,
    };

    Type type = Type::Pause;
    double seconds = 0.0;
    std::uint64_t session = 0;
};

struct Biquad {
    double b0 = 1.0;
    double b1 = 0.0;
    double b2 = 0.0;
    double a1 = 0.0;
    double a2 = 0.0;
    bool bypass = true;
};

struct BiquadState {
    double x1 = 0.0;
    double x2 = 0.0;
    double y1 = 0.0;
    double y2 = 0.0;
};

struct DspSnapshot {
    bool enabled = false;
    std::uint64_t generation = 0;
    std::array<float, MediaEnginePlayer::EqualizerBandCount> gains{};
};

std::wstring TrimMetadata(std::wstring value) {
    const auto notSpace = [](wchar_t character) {
        return std::iswspace(character) == 0;
    };
    const auto first = std::find_if(value.begin(), value.end(), notSpace);
    if (first == value.end()) {
        return {};
    }
    const auto last = std::find_if(value.rbegin(), value.rend(), notSpace).base();
    return std::wstring(first, last);
}

std::wstring Utf8ToWide(const char* text) {
    if (text == nullptr || *text == '\0') {
        return {};
    }
    const int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (length <= 1) {
        return {};
    }
    std::vector<wchar_t> buffer(static_cast<std::size_t>(length));
    if (MultiByteToWideChar(CP_UTF8, 0, text, -1, buffer.data(), length) == 0) {
        return {};
    }
    return buffer.data();
}

std::wstring ReadProperty(IPropertyStore* store, REFPROPERTYKEY key) {
    PROPVARIANT value;
    PropVariantInit(&value);
    std::wstring text;
    if (SUCCEEDED(store->GetValue(key, &value))) {
        if (value.vt == (VT_VECTOR | VT_LPWSTR) && value.calpwstr.pElems != nullptr) {
            for (ULONG index = 0; index < value.calpwstr.cElems; ++index) {
                const std::wstring item = TrimMetadata(value.calpwstr.pElems[index]);
                if (item.empty()) {
                    continue;
                }
                if (!text.empty()) {
                    text += L"; ";
                }
                text += item;
            }
        } else {
            wchar_t* converted = nullptr;
            if (SUCCEEDED(PropVariantToStringAlloc(value, &converted)) && converted != nullptr) {
                text = converted;
                CoTaskMemFree(converted);
            }
        }
    }
    PropVariantClear(&value);
    return TrimMetadata(std::move(text));
}

void ReadShellMetadata(const std::wstring& path, MediaMetadata& metadata) {
    ComPtr<IPropertyStore> store;
    if (FAILED(SHGetPropertyStoreFromParsingName(path.c_str(), nullptr, GPS_BESTEFFORT,
        IID_PPV_ARGS(store.GetAddressOf())))) {
        return;
    }
    metadata.title = ReadProperty(store.Get(), PKEY_Title);
    metadata.artist = ReadProperty(store.Get(), PKEY_Music_Artist);
    metadata.album = ReadProperty(store.Get(), PKEY_Music_AlbumTitle);
}

void ReadVorbisComments(stb_vorbis* vorbis, MediaMetadata& metadata) {
    const stb_vorbis_comment comments = stb_vorbis_get_comment(vorbis);
    for (int index = 0; index < comments.comment_list_length; ++index) {
        const char* comment = comments.comment_list[index];
        if (comment == nullptr) {
            continue;
        }
        const char* separator = std::strchr(comment, '=');
        if (separator == nullptr) {
            continue;
        }
        std::string name(comment, separator - comment);
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char character) {
            return static_cast<char>(std::toupper(character));
        });
        std::wstring* target = name == "TITLE" ? &metadata.title :
            name == "ARTIST" ? &metadata.artist : name == "ALBUM" ? &metadata.album : nullptr;
        if (target == nullptr || !target->empty()) {
            continue;
        }
        *target = TrimMetadata(Utf8ToWide(separator + 1));
    }
}

} // namespace

struct MediaEnginePlayer::Impl {
    explicit Impl(HWND window) : eventWindow_(window) {
    }

    ~Impl() {
        Shutdown();
    }

    bool Play(const std::wstring& path, std::wstring& error) {
        error.clear();
        if (shutdown_.load(std::memory_order_acquire)) {
            error = L"播放器已关闭";
            return false;
        }

        InvalidateAndStop();
        if (path.empty()) {
            error = L"音频文件路径为空";
            return false;
        }

        if (path.size() > (std::numeric_limits<DWORD>::max() - 64) / 3) {
            error = L"音频文件路径过长";
            return false;
        }
        const DWORD capacity = static_cast<DWORD>(std::max<std::size_t>(4096, path.size() * 3 + 64));
        std::vector<wchar_t> urlBuffer(capacity, L'\0');
        DWORD urlLength = capacity;
        const HRESULT urlResult = UrlCreateFromPathW(path.c_str(), urlBuffer.data(), &urlLength, 0);
        if (FAILED(urlResult)) {
            error = FormatHResult(L"无法转换音频文件路径", urlResult);
            return false;
        }
        std::wstring url(urlBuffer.data());

        DeviceFormat deviceFormat;
        if (!PrepareDefaultDevice(deviceFormat, error)) {
            return false;
        }
        if (deviceFormat.sampleRate > std::numeric_limits<UINT32>::max() /
            (static_cast<UINT32>(deviceFormat.channels) * sizeof(float))) {
            error = L"音频设备采样率超出支持范围";
            return false;
        }

        if (!controlEvent_) {
            controlEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!controlEvent_) {
                error = FormatHResult(L"无法创建音频控制事件",
                    HRESULT_FROM_WIN32(GetLastError()));
                return false;
            }
        }

        const std::uint64_t session = session_.load(std::memory_order_acquire);
        stopRequested_.store(false, std::memory_order_release);
        loaded_.store(true, std::memory_order_release);
        playing_.store(true, std::memory_order_release);
        paused_.store(false, std::memory_order_release);
        currentTime_.store(0.0, std::memory_order_release);
        duration_.store(0.0, std::memory_order_release);

        try {
            worker_ = std::thread([this, session, url = std::move(url), path, deviceFormat]() mutable {
                RenderThreadMain(session, url, path, deviceFormat);
            });
        } catch (...) {
            loaded_.store(false, std::memory_order_release);
            playing_.store(false, std::memory_order_release);
            paused_.store(false, std::memory_order_release);
            error = L"无法启动音频渲染线程";
            return false;
        }
        return true;
    }

    void Pause() {
        if (shutdown_.load(std::memory_order_acquire) ||
            !loaded_.load(std::memory_order_acquire) ||
            !playing_.load(std::memory_order_acquire)) {
            return;
        }
        playing_.store(false, std::memory_order_release);
        paused_.store(true, std::memory_order_release);
        EnqueueCommand(Command{ Command::Type::Pause, 0.0, SessionId() });
    }

    void Resume() {
        if (shutdown_.load(std::memory_order_acquire) ||
            !loaded_.load(std::memory_order_acquire) ||
            !paused_.load(std::memory_order_acquire)) {
            return;
        }
        paused_.store(false, std::memory_order_release);
        playing_.store(true, std::memory_order_release);
        EnqueueCommand(Command{ Command::Type::Resume, 0.0, SessionId() });
    }

    void Stop() {
        InvalidateAndStop();
    }

    void Seek(double seconds) {
        if (!loaded_.load(std::memory_order_acquire) || !std::isfinite(seconds)) {
            return;
        }
        seconds = std::max(0.0, seconds);
        const double duration = duration_.load(std::memory_order_acquire);
        if (duration > 0.0) {
            seconds = std::min(seconds, duration);
        }
        EnqueueCommand(Command{ Command::Type::Seek, seconds, SessionId() });
    }

    void SetVolume(int volume) {
        volume = std::clamp(volume, 0, 100);
        volume_.store(static_cast<float>(volume) / 100.0f, std::memory_order_release);
    }

    void SetMuted(bool muted) {
        muted_.store(muted, std::memory_order_release);
    }

    void Shutdown() {
        if (shutdown_.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        InvalidateAndStop();
        if (controlEvent_) {
            CloseHandle(controlEvent_);
            controlEvent_ = nullptr;
        }
    }

    bool IsLoaded() const {
        return loaded_.load(std::memory_order_acquire);
    }

    bool IsPlaying() const {
        return playing_.load(std::memory_order_acquire);
    }

    bool IsPaused() const {
        return paused_.load(std::memory_order_acquire);
    }

    double CurrentTime() const {
        return currentTime_.load(std::memory_order_acquire);
    }

    double Duration() const {
        return duration_.load(std::memory_order_acquire);
    }

    std::uint64_t SessionId() const {
        return session_.load(std::memory_order_acquire);
    }

    std::vector<MediaEvent> DrainEvents() {
        std::lock_guard<std::mutex> lock(eventMutex_);
        std::vector<MediaEvent> result;
        result.reserve(events_.size());
        for (MediaEvent& event : events_) {
            result.push_back(std::move(event));
        }
        events_.clear();
        return result;
    }

    void SetEqualizerEnabled(bool enabled) {
        std::lock_guard<std::mutex> lock(dspMutex_);
        if (equalizerEnabled_ != enabled) {
            equalizerEnabled_ = enabled;
            ++dspGeneration_;
        }
    }

    bool IsEqualizerEnabled() const {
        std::lock_guard<std::mutex> lock(dspMutex_);
        return equalizerEnabled_;
    }

    void SetEqualizerGain(int band, float gainDb) {
        if (band < 0 || band >= MediaEnginePlayer::EqualizerBandCount || !std::isfinite(gainDb)) {
            return;
        }
        gainDb = std::clamp(gainDb, -12.0f, 12.0f);
        std::lock_guard<std::mutex> lock(dspMutex_);
        if (equalizerGains_[static_cast<std::size_t>(band)] != gainDb) {
            equalizerGains_[static_cast<std::size_t>(band)] = gainDb;
            ++dspGeneration_;
        }
    }

    float GetEqualizerGain(int band) const {
        if (band < 0 || band >= MediaEnginePlayer::EqualizerBandCount) {
            return 0.0f;
        }
        std::lock_guard<std::mutex> lock(dspMutex_);
        return equalizerGains_[static_cast<std::size_t>(band)];
    }

    std::array<float, MediaEnginePlayer::SpectrumBandCount> GetSpectrum() const {
        std::lock_guard<std::mutex> lock(spectrumMutex_);
        return spectrum_;
    }

    std::array<float, MediaEnginePlayer::WaveformPointCount> GetWaveform() const {
        std::array<float, MediaEnginePlayer::WaveformPointCount> result{};
        std::lock_guard<std::mutex> lock(waveformMutex_);
        // 取最近一个完整 FFT 窗口的采样，等间隔重采样到显示点数。
        const std::size_t span = FftSize;
        for (int i = 0; i < MediaEnginePlayer::WaveformPointCount; ++i) {
            const std::size_t offset = span - 1 -
                static_cast<std::size_t>(i) * span /
                static_cast<std::size_t>(MediaEnginePlayer::WaveformPointCount);
            const std::size_t index = (fftWritePosition_ + FftSize - 1 - offset) % FftSize;
            result[static_cast<std::size_t>(i)] = fftHistory_[index];
        }
        return result;
    }

    void InvalidateAndStop() {
        session_.fetch_add(1, std::memory_order_acq_rel);
        loaded_.store(false, std::memory_order_release);
        playing_.store(false, std::memory_order_release);
        paused_.store(false, std::memory_order_release);
        currentTime_.store(0.0, std::memory_order_release);
        duration_.store(0.0, std::memory_order_release);
        stopRequested_.store(true, std::memory_order_release);
        if (controlEvent_) {
            SetEvent(controlEvent_);
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        stopRequested_.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(commandMutex_);
            commands_.clear();
        }
        {
            std::lock_guard<std::mutex> lock(eventMutex_);
            events_.clear();
        }
        ClearSpectrum();
    }

    void EnqueueCommand(const Command& command) {
        if (command.session != SessionId() || shutdown_.load(std::memory_order_acquire)) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(commandMutex_);
            if (command.session != SessionId()) {
                return;
            }
            commands_.push_back(command);
        }
        if (controlEvent_) {
            SetEvent(controlEvent_);
        }
    }

    void PostEvent(std::uint64_t session, MediaEventType type, const std::wstring& error = L"") {
        if (session != SessionId()) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(eventMutex_);
            if (session != SessionId()) {
                return;
            }
            events_.push_back(MediaEvent{ session, type, error });
        }
        if (eventWindow_) {
            PostMessageW(eventWindow_, WM_APP + 1, 0, 0);
        }
    }

    void ClearSpectrum() {
        std::lock_guard<std::mutex> lock(spectrumMutex_);
        spectrum_.fill(0.0f);
    }

    void ResetWorkerState() {
        reader_.Reset();
        oggActive_ = false;
        oggReadFrame_ = 0;
        oggPcmFrames_ = 0;
        std::vector<float>().swap(oggPcm_);
        renderClient_.Reset();
        audioClient_.Reset();
        ReleasePendingBuffer();
        if (audioEvent_) {
            CloseHandle(audioEvent_);
            audioEvent_ = nullptr;
        }
        audioStarted_ = false;
        bufferFrames_ = 0;
        sampleRate_ = 0;
        channels_ = 0;
        decoderEof_ = false;
        endedPosted_ = false;
        hasTimeline_ = false;
        submittedEndSeconds_ = 0.0;
        appliedDspGeneration_ = 0;
        {
            std::lock_guard<std::mutex> lock(waveformMutex_);
            fftHistory_.fill(0.0f);
            fftWritePosition_ = 0;
        }
        samplesUntilSpectrum_ = SpectrumHopSize;
        ClearSpectrum();
    }

    void ReadDuration(std::uint64_t session) {
        PROPVARIANT value;
        PropVariantInit(&value);
        const HRESULT result = reader_->GetPresentationAttribute(
            MediaSourceStream, MF_PD_DURATION, &value);
        double seconds = 0.0;
        if (SUCCEEDED(result)) {
            if (value.vt == VT_UI8) {
                seconds = static_cast<double>(value.uhVal.QuadPart) / HundredNanosecondsPerSecond;
            } else if (value.vt == VT_I8 && value.hVal.QuadPart > 0) {
                seconds = static_cast<double>(value.hVal.QuadPart) / HundredNanosecondsPerSecond;
            }
        }
        PropVariantClear(&value);
        if (session == SessionId()) {
            duration_.store(std::isfinite(seconds) ? std::max(0.0, seconds) : 0.0,
                std::memory_order_release);
        }
    }

    void ConfigureReader(DeviceFormat& streamFormat) {
        Check(MFCreateSourceReaderFromURL(pendingUrl_.c_str(), nullptr, reader_.GetAddressOf()),
            L"无法打开或解码音频文件");
        Check(reader_->SetStreamSelection(AllStreams, FALSE),
            L"无法配置音频流");
        Check(reader_->SetStreamSelection(FirstAudioStream, TRUE),
            L"文件中没有可播放的音频流");

        ComPtr<IMFMediaType> requestedType;
        Check(MFCreateMediaType(requestedType.GetAddressOf()), L"无法创建音频输出格式");
        Check(requestedType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio),
            L"无法设置音频输出类型");
        Check(requestedType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float),
            L"无法设置浮点 PCM 输出");
        Check(reader_->SetCurrentMediaType(FirstAudioStream,
            nullptr, requestedType.Get()), L"音频无法解码为浮点 PCM 格式");
        ReadCurrentMediaType(streamFormat);
    }

    void ConfigureOgg(const std::wstring& path, const DeviceFormat& deviceFormat) {
        std::ifstream input(std::filesystem::path(path), std::ios::binary | std::ios::ate);
        if (!input) {
            throw WorkerError{ L"无法打开 OGG 音频文件" };
        }
        const std::streamoff length = input.tellg();
        if (length <= 0 || length > std::numeric_limits<int>::max()) {
            throw WorkerError{ L"OGG 文件为空或超出解码器支持的大小" };
        }
        std::vector<unsigned char> encoded(static_cast<std::size_t>(length));
        input.seekg(0, std::ios::beg);
        if (!input.read(reinterpret_cast<char*>(encoded.data()), length)) {
            throw WorkerError{ L"读取 OGG 音频文件失败" };
        }

        std::size_t oggOffset = 0;
        if (encoded.size() >= 10 && encoded[0] == 'I' && encoded[1] == 'D' && encoded[2] == '3') {
            const std::size_t tagSize = (static_cast<std::size_t>(encoded[6] & 0x7f) << 21) |
                (static_cast<std::size_t>(encoded[7] & 0x7f) << 14) |
                (static_cast<std::size_t>(encoded[8] & 0x7f) << 7) |
                static_cast<std::size_t>(encoded[9] & 0x7f);
            oggOffset = 10 + tagSize + ((encoded[5] & 0x10) != 0 ? 10 : 0);
        }
        if (oggOffset > encoded.size()) {
            throw WorkerError{ L"OGG 文件的 ID3 标签长度无效" };
        }
        const unsigned char signature[] = { 'O', 'g', 'g', 'S' };
        const auto marker = std::search(encoded.begin() + oggOffset, encoded.end(), signature, signature + 4);
        if (marker == encoded.end()) {
            throw WorkerError{ L"文件中没有有效的 OGG 音频数据" };
        }
        oggOffset = static_cast<std::size_t>(std::distance(encoded.begin(), marker));

        int sourceChannels = 0;
        int sourceRate = 0;
        short* decoded = nullptr;
        const int sourceFrameCount = stb_vorbis_decode_memory(encoded.data() + oggOffset,
            static_cast<int>(encoded.size() - oggOffset), &sourceChannels, &sourceRate, &decoded);
        struct FreeDecoded {
            void operator()(short* value) const { std::free(value); }
        };
        std::unique_ptr<short, FreeDecoded> sourcePcm(decoded);
        if (sourceFrameCount <= 0 || sourceChannels <= 0 || sourceRate <= 0 || !sourcePcm) {
            throw WorkerError{ L"OGG Vorbis 解码失败，文件可能损坏或使用了其他 OGG 编码" };
        }

        const std::uint64_t outputFrameCount =
            (static_cast<std::uint64_t>(sourceFrameCount) * deviceFormat.sampleRate + sourceRate - 1) /
            static_cast<unsigned int>(sourceRate);
        if (outputFrameCount == 0 || outputFrameCount > std::numeric_limits<std::size_t>::max() /
            static_cast<UINT32>(deviceFormat.channels)) {
            throw WorkerError{ L"OGG 音频时长或声道数超出支持范围" };
        }
        oggPcm_.resize(static_cast<std::size_t>(outputFrameCount) * deviceFormat.channels);
        const double sourceStep = static_cast<double>(sourceRate) / deviceFormat.sampleRate;
        for (std::size_t outputFrame = 0; outputFrame < outputFrameCount; ++outputFrame) {
            const double sourcePosition = outputFrame * sourceStep;
            const std::size_t left = std::min<std::size_t>(static_cast<std::size_t>(sourcePosition),
                static_cast<std::size_t>(sourceFrameCount - 1));
            const std::size_t right = std::min(left + 1, static_cast<std::size_t>(sourceFrameCount - 1));
            const float fraction = static_cast<float>(sourcePosition - left);
            for (UINT32 channel = 0; channel < deviceFormat.channels; ++channel) {
                float leftSample = 0.0f;
                float rightSample = 0.0f;
                if (sourceChannels == 1) {
                    leftSample = sourcePcm.get()[left] / 32768.0f;
                    rightSample = sourcePcm.get()[right] / 32768.0f;
                } else if (deviceFormat.channels == 1) {
                    for (int sourceChannel = 0; sourceChannel < sourceChannels; ++sourceChannel) {
                        leftSample += sourcePcm.get()[left * sourceChannels + sourceChannel] / 32768.0f;
                        rightSample += sourcePcm.get()[right * sourceChannels + sourceChannel] / 32768.0f;
                    }
                    leftSample /= sourceChannels;
                    rightSample /= sourceChannels;
                } else if (channel < static_cast<UINT32>(sourceChannels)) {
                    leftSample = sourcePcm.get()[left * sourceChannels + channel] / 32768.0f;
                    rightSample = sourcePcm.get()[right * sourceChannels + channel] / 32768.0f;
                }
                oggPcm_[outputFrame * deviceFormat.channels + channel] =
                    std::clamp(leftSample + (rightSample - leftSample) * fraction, -1.0f, 1.0f);
            }
        }

        oggPcmFrames_ = static_cast<std::size_t>(outputFrameCount);
        oggReadFrame_ = 0;
        oggActive_ = true;
        duration_.store(static_cast<double>(sourceFrameCount) / sourceRate, std::memory_order_release);
    }

    void ReadCurrentMediaType(DeviceFormat& streamFormat) {
        ComPtr<IMFMediaType> currentType;
        Check(reader_->GetCurrentMediaType(FirstAudioStream,
            currentType.GetAddressOf()), L"无法读取解码器输出格式");
        GUID subtype = GUID_NULL;
        Check(currentType->GetGUID(MF_MT_SUBTYPE, &subtype), L"无法读取 PCM 子类型");
        const UINT32 actualRate = MFGetAttributeUINT32(currentType.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0);
        const UINT32 actualChannels = MFGetAttributeUINT32(currentType.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0);
        const UINT32 actualBits = MFGetAttributeUINT32(currentType.Get(), MF_MT_AUDIO_BITS_PER_SAMPLE, 0);
        if (subtype != MFAudioFormat_Float || actualBits != 32 || actualRate == 0 ||
            actualChannels == 0 || actualChannels > 64 ||
            actualRate > std::numeric_limits<UINT32>::max() / (actualChannels * sizeof(float))) {
            throw WorkerError{ L"解码器未能提供有效的 32 位 float PCM 格式" };
        }
        streamFormat.sampleRate = actualRate;
        streamFormat.channels = static_cast<UINT16>(actualChannels);
        streamFormat.channelMask = MFGetAttributeUINT32(currentType.Get(), MF_MT_AUDIO_CHANNEL_MASK, 0);
        if (streamFormat.channelMask == 0) {
            streamFormat.channelMask = DefaultChannelMask(streamFormat.channels);
        }
    }

    void ValidateCurrentMediaType(const DeviceFormat& streamFormat) {
        DeviceFormat currentFormat;
        ReadCurrentMediaType(currentFormat);
        if (currentFormat.sampleRate != streamFormat.sampleRate ||
            currentFormat.channels != streamFormat.channels) {
            throw WorkerError{ L"解码器输出格式在播放中发生了不支持的变化" };
        }
    }

    void ConfigureAudioClient(const DeviceFormat& streamFormat, bool convertFormat) {
        ComPtr<IMMDeviceEnumerator> enumerator;
        Check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
            IID_PPV_ARGS(enumerator.GetAddressOf())), L"无法创建渲染线程音频设备枚举器");
        ComPtr<IMMDevice> device;
        Check(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.GetAddressOf()),
            L"渲染线程找不到默认音频播放设备");
        Check(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
            reinterpret_cast<void**>(audioClient_.GetAddressOf())), L"无法激活音频渲染客户端");

        WAVEFORMATEXTENSIBLE format{};
        format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        format.Format.nChannels = streamFormat.channels;
        format.Format.nSamplesPerSec = streamFormat.sampleRate;
        format.Format.wBitsPerSample = 32;
        format.Format.nBlockAlign = static_cast<WORD>(streamFormat.channels * sizeof(float));
        format.Format.nAvgBytesPerSec = streamFormat.sampleRate * format.Format.nBlockAlign;
        format.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        format.Samples.wValidBitsPerSample = 32;
        format.dwChannelMask = streamFormat.channelMask;
        format.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

        DWORD streamFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
        if (convertFormat) {
            streamFlags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        }
        Check(audioClient_->Initialize(AUDCLNT_SHAREMODE_SHARED,
            streamFlags, AudioBufferDuration, 0,
            &format.Format, nullptr), L"WASAPI 无法初始化事件驱动浮点音频输出");
        Check(audioClient_->GetBufferSize(&bufferFrames_), L"无法读取 WASAPI 缓冲区大小");
        if (bufferFrames_ == 0) {
            throw WorkerError{ L"WASAPI 返回了空音频缓冲区" };
        }

        audioEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!audioEvent_) {
            throw WorkerError{ FormatHResult(L"无法创建 WASAPI 渲染事件",
                HRESULT_FROM_WIN32(GetLastError())) };
        }
        Check(audioClient_->SetEventHandle(audioEvent_), L"无法绑定 WASAPI 渲染事件");
        Check(audioClient_->GetService(IID_PPV_ARGS(renderClient_.GetAddressOf())),
            L"无法获取 WASAPI 音频渲染服务");
        sampleRate_ = streamFormat.sampleRate;
        channels_ = streamFormat.channels;
    }

    bool HasPendingSamples() const {
        return pendingData_ != nullptr && pendingFrameOffset_ < pendingFrameCount_;
    }

    void ReleasePendingBuffer() {
        if (pendingBuffer_ && pendingData_) {
            pendingBuffer_->Unlock();
        }
        pendingBuffer_.Reset();
        pendingData_ = nullptr;
        pendingBytes_ = 0;
        pendingFrameOffset_ = 0;
        pendingFrameCount_ = 0;
        pendingTimestamp_ = 0;
    }

    void ReadNextSample(const DeviceFormat& deviceFormat) {
        if (oggActive_) {
            if (oggReadFrame_ >= oggPcmFrames_) {
                decoderEof_ = true;
                return;
            }
            constexpr std::size_t ChunkFrames = 4096;
            const std::size_t frames = std::min(ChunkFrames, oggPcmFrames_ - oggReadFrame_);
            pendingData_ = reinterpret_cast<BYTE*>(oggPcm_.data() + oggReadFrame_ * channels_);
            pendingBytes_ = static_cast<DWORD>(frames * channels_ * sizeof(float));
            pendingFrameCount_ = frames;
            pendingFrameOffset_ = 0;
            pendingTimestamp_ = static_cast<LONGLONG>(std::llround(
                static_cast<double>(oggReadFrame_) / sampleRate_ * HundredNanosecondsPerSecond));
            oggReadFrame_ += frames;
            return;
        }

        DWORD actualStream = 0;
        DWORD streamFlags = 0;
        LONGLONG timestamp = 0;
        ComPtr<IMFSample> sample;
        Check(reader_->ReadSample(FirstAudioStream, 0, &actualStream,
            &streamFlags, &timestamp, sample.GetAddressOf()), L"读取音频采样失败");
        if ((streamFlags & MF_SOURCE_READERF_ERROR) != 0) {
            throw WorkerError{ L"音频源报告了解码错误" };
        }
        if ((streamFlags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0) {
            ValidateCurrentMediaType(deviceFormat);
        }
        if ((streamFlags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
            decoderEof_ = true;
        }
        if (!sample) {
            return;
        }

        ComPtr<IMFMediaBuffer> buffer;
        Check(sample->ConvertToContiguousBuffer(buffer.GetAddressOf()),
            L"无法取得连续 PCM 缓冲区");
        BYTE* data = nullptr;
        DWORD maximumLength = 0;
        DWORD currentLength = 0;
        Check(buffer->Lock(&data, &maximumLength, &currentLength), L"无法锁定 PCM 缓冲区");
        if (currentLength > maximumLength) {
            buffer->Unlock();
            throw WorkerError{ L"PCM 缓冲区长度无效" };
        }
        const UINT32 blockAlign = static_cast<UINT32>(channels_) * sizeof(float);
        if ((currentLength % blockAlign) != 0) {
            buffer->Unlock();
            throw WorkerError{ L"PCM 数据未按完整音频帧对齐" };
        }
        if (currentLength == 0) {
            buffer->Unlock();
            return;
        }

        pendingBuffer_ = buffer;
        pendingData_ = data;
        pendingBytes_ = currentLength;
        pendingFrameCount_ = currentLength / blockAlign;
        pendingFrameOffset_ = 0;
        pendingTimestamp_ = timestamp;
    }

    DspSnapshot SnapshotDsp() const {
        std::lock_guard<std::mutex> lock(dspMutex_);
        return DspSnapshot{ equalizerEnabled_, dspGeneration_, equalizerGains_ };
    }

    void ConfigureEqualizer(const DspSnapshot& snapshot) {
        if (snapshot.generation == appliedDspGeneration_) {
            return;
        }
        for (std::size_t band = 0; band < equalizer_.size(); ++band) {
            Biquad& filter = equalizer_[band];
            filter = Biquad{};
            const float gain = snapshot.gains[band];
            const double frequency = EqualizerFrequencies[band];
            if (!snapshot.enabled || gain == 0.0f || frequency >= sampleRate_ * 0.5) {
                continue;
            }

            const double amplitude = std::pow(10.0, static_cast<double>(gain) / 40.0);
            const double omega = 2.0 * Pi * frequency / sampleRate_;
            const double sine = std::sin(omega);
            const double cosine = std::cos(omega);
            const double alpha = sine / 2.0;
            const double a0 = 1.0 + alpha / amplitude;
            filter.b0 = (1.0 + alpha * amplitude) / a0;
            filter.b1 = (-2.0 * cosine) / a0;
            filter.b2 = (1.0 - alpha * amplitude) / a0;
            filter.a1 = (-2.0 * cosine) / a0;
            filter.a2 = (1.0 - alpha / amplitude) / a0;
            filter.bypass = false;
        }
        for (auto& states : equalizerStates_) {
            states.assign(channels_, BiquadState{});
        }
        appliedDspGeneration_ = snapshot.generation;
    }

    void ComputeSpectrum() {
        std::array<std::complex<float>, FftSize> values;
        for (std::size_t i = 0; i < FftSize; ++i) {
            const std::size_t source = (fftWritePosition_ + i) % FftSize;
            const double window = 0.5 - 0.5 * std::cos(2.0 * Pi * i / (FftSize - 1));
            values[i] = std::complex<float>(static_cast<float>(fftHistory_[source] * window), 0.0f);
        }

        for (std::size_t i = 1, j = 0; i < FftSize; ++i) {
            std::size_t bit = FftSize >> 1;
            for (; (j & bit) != 0; bit >>= 1) {
                j ^= bit;
            }
            j ^= bit;
            if (i < j) {
                std::swap(values[i], values[j]);
            }
        }
        for (std::size_t length = 2; length <= FftSize; length <<= 1) {
            const double angle = -2.0 * Pi / length;
            const std::complex<float> step(static_cast<float>(std::cos(angle)),
                static_cast<float>(std::sin(angle)));
            const std::size_t half = length / 2;
            for (std::size_t start = 0; start < FftSize; start += length) {
                std::complex<float> factor(1.0f, 0.0f);
                for (std::size_t j = 0; j < half; ++j) {
                    const std::complex<float> even = values[start + j];
                    const std::complex<float> odd = values[start + j + half] * factor;
                    values[start + j] = even + odd;
                    values[start + j + half] = even - odd;
                    factor *= step;
                }
            }
        }

        std::array<float, MediaEnginePlayer::SpectrumBandCount> result{};
        const double minimumFrequency = 20.0;
        const double maximumFrequency = std::min(20000.0, sampleRate_ * 0.5);
        if (maximumFrequency > minimumFrequency) {
            for (std::size_t band = 0; band < result.size(); ++band) {
                const double low = minimumFrequency * std::pow(maximumFrequency / minimumFrequency,
                    static_cast<double>(band) / result.size());
                const double high = minimumFrequency * std::pow(maximumFrequency / minimumFrequency,
                    static_cast<double>(band + 1) / result.size());
                int first = std::max(1, static_cast<int>(std::ceil(low * FftSize / sampleRate_)));
                int last = std::min(static_cast<int>(FftSize / 2 - 1),
                    static_cast<int>(std::floor(high * FftSize / sampleRate_)));
                if (last < first) {
                    const int center = static_cast<int>(std::lround(
                        std::sqrt(low * high) * FftSize / sampleRate_));
                    first = std::clamp(center, 1, static_cast<int>(FftSize / 2 - 1));
                    last = first;
                }
                double energy = 0.0;
                for (int bin = first; bin <= last; ++bin) {
                    energy += std::norm(values[static_cast<std::size_t>(bin)]);
                }
                const double amplitude = std::sqrt(energy / (last - first + 1)) * 4.0 / FftSize;
                const double decibels = 20.0 * std::log10(std::max(amplitude, 1.0e-6));
                const double normalized = std::clamp((decibels + 60.0) / 60.0, 0.0, 1.0);
                result[band] = static_cast<float>(normalized);
            }
        }
        {
            std::lock_guard<std::mutex> lock(spectrumMutex_);
            spectrum_ = result;
        }
    }

    void PushSpectrumSample(float sample) {
        {
            std::lock_guard<std::mutex> lock(waveformMutex_);
            fftHistory_[fftWritePosition_] = sample;
            fftWritePosition_ = (fftWritePosition_ + 1) % FftSize;
        }
        if (samplesUntilSpectrum_ > 0) {
            --samplesUntilSpectrum_;
        }
        if (samplesUntilSpectrum_ == 0) {
            ComputeSpectrum();
            samplesUntilSpectrum_ = SpectrumHopSize;
        }
    }

    void ProcessFrames(float* output, const float* input, UINT32 frames) {
        const DspSnapshot snapshot = SnapshotDsp();
        ConfigureEqualizer(snapshot);
        const float outputGain = muted_.load(std::memory_order_acquire)
            ? 0.0f : volume_.load(std::memory_order_acquire);

        for (UINT32 frame = 0; frame < frames; ++frame) {
            double mono = 0.0;
            for (UINT32 channel = 0; channel < channels_; ++channel) {
                const std::size_t index = static_cast<std::size_t>(frame) * channels_ + channel;
                double sample = input[index];
                if (!std::isfinite(sample)) {
                    sample = 0.0;
                }
                if (snapshot.enabled) {
                    for (std::size_t band = 0; band < equalizer_.size(); ++band) {
                        const Biquad& filter = equalizer_[band];
                        if (filter.bypass) {
                            continue;
                        }
                        BiquadState& state = equalizerStates_[band][channel];
                        const double filtered = filter.b0 * sample + filter.b1 * state.x1 +
                            filter.b2 * state.x2 - filter.a1 * state.y1 - filter.a2 * state.y2;
                        state.x2 = state.x1;
                        state.x1 = sample;
                        state.y2 = state.y1;
                        state.y1 = filtered;
                        sample = filtered;
                    }
                }
                sample *= outputGain;
                if (!std::isfinite(sample)) {
                    sample = 0.0;
                }
                sample = std::clamp(sample, -1.0, 1.0);
                output[index] = static_cast<float>(sample);
                mono += sample;
            }
            PushSpectrumSample(static_cast<float>(mono / channels_));
        }
    }

    void UpdateCurrentTime(UINT32 padding) {
        if (!hasTimeline_ || sampleRate_ == 0) {
            return;
        }
        double position = submittedEndSeconds_ - static_cast<double>(padding) / sampleRate_;
        position = std::max(0.0, position);
        const double duration = duration_.load(std::memory_order_acquire);
        if (duration > 0.0) {
            position = std::min(position, duration);
        }
        currentTime_.store(position, std::memory_order_release);
    }

    void FillAudio(const DeviceFormat& deviceFormat) {
        UINT32 padding = 0;
        Check(audioClient_->GetCurrentPadding(&padding), L"无法读取 WASAPI 已排队音频");
        while (padding < bufferFrames_ && !stopRequested_.load(std::memory_order_acquire)) {
            if (!HasPendingSamples()) {
                if (decoderEof_) {
                    break;
                }
                ReadNextSample(deviceFormat);
                if (!HasPendingSamples()) {
                    break;
                }
            }

            const UINT32 available = bufferFrames_ - padding;
            BYTE* rawOutput = nullptr;
            Check(renderClient_->GetBuffer(available, &rawOutput), L"无法取得 WASAPI 输出缓冲区");
            const std::size_t pendingFrames = pendingFrameCount_ - pendingFrameOffset_;
            const UINT32 frames = static_cast<UINT32>(std::min<std::size_t>(pendingFrames, available));
            const float* input = reinterpret_cast<const float*>(
                pendingData_ + pendingFrameOffset_ * channels_ * sizeof(float));
            float* output = reinterpret_cast<float*>(rawOutput);
            try {
                ProcessFrames(output, input, frames);
            } catch (...) {
                renderClient_->ReleaseBuffer(0, AUDCLNT_BUFFERFLAGS_SILENT);
                throw;
            }
            Check(renderClient_->ReleaseBuffer(frames, 0), L"无法提交 WASAPI 音频缓冲区");

            const double samplePosition = static_cast<double>(pendingTimestamp_) /
                HundredNanosecondsPerSecond + static_cast<double>(pendingFrameOffset_) / sampleRate_;
            if (!hasTimeline_ || (padding == 0 &&
                std::abs(samplePosition - submittedEndSeconds_) > 0.5)) {
                submittedEndSeconds_ = samplePosition;
                hasTimeline_ = true;
            }
            submittedEndSeconds_ += static_cast<double>(frames) / sampleRate_;
            pendingFrameOffset_ += frames;
            padding += frames;
            UpdateCurrentTime(padding);
            if (!HasPendingSamples()) {
                ReleasePendingBuffer();
            }
        }
    }

    void PerformSeek(double seconds, const DeviceFormat& deviceFormat) {
        seconds = std::max(0.0, seconds);
        const double duration = duration_.load(std::memory_order_acquire);
        if (duration > 0.0) {
            seconds = std::min(seconds, duration);
        }

        if (audioStarted_) {
            Check(audioClient_->Stop(), L"Seek 前停止 WASAPI 失败");
            audioStarted_ = false;
        }
        Check(audioClient_->Reset(), L"Seek 时清空 WASAPI 缓冲区失败");
        ReleasePendingBuffer();

        if (oggActive_) {
            const std::uint64_t requestedFrame = static_cast<std::uint64_t>(std::llround(seconds * sampleRate_));
            oggReadFrame_ = static_cast<std::size_t>(std::min<std::uint64_t>(requestedFrame, oggPcmFrames_));
        } else {
            PROPVARIANT position;
            PropVariantInit(&position);
            position.vt = VT_I8;
            position.hVal.QuadPart = static_cast<LONGLONG>(std::llround(
                seconds * HundredNanosecondsPerSecond));
            const HRESULT seekResult = reader_->SetCurrentPosition(GUID_NULL, position);
            PropVariantClear(&position);
            Check(seekResult, L"音频源不支持定位到指定位置");
            Check(reader_->Flush(FirstAudioStream), L"定位后刷新音频源失败");
        }

        decoderEof_ = false;
        endedPosted_ = false;
        hasTimeline_ = false;
        submittedEndSeconds_ = seconds;
        currentTime_.store(seconds, std::memory_order_release);
        appliedDspGeneration_ = 0;
        {
            std::lock_guard<std::mutex> lock(waveformMutex_);
            fftHistory_.fill(0.0f);
            fftWritePosition_ = 0;
        }
        samplesUntilSpectrum_ = SpectrumHopSize;
        ClearSpectrum();

        FillAudio(deviceFormat);
        if (playing_.load(std::memory_order_acquire)) {
            Check(audioClient_->Start(), L"Seek 后重新启动 WASAPI 失败");
            audioStarted_ = true;
        }
    }

    void ProcessCommands(const std::uint64_t session, const DeviceFormat& deviceFormat) {
        std::deque<Command> commands;
        {
            std::lock_guard<std::mutex> lock(commandMutex_);
            commands.swap(commands_);
        }
        for (const Command& command : commands) {
            if (command.session != session || command.session != SessionId()) {
                continue;
            }
            switch (command.type) {
            case Command::Type::Pause:
                if (audioStarted_) {
                    Check(audioClient_->Stop(), L"暂停 WASAPI 播放失败");
                    audioStarted_ = false;
                }
                PostEvent(session, MediaEventType::StateChanged);
                break;
            case Command::Type::Resume:
                if (!audioStarted_ && !endedPosted_) {
                    FillAudio(deviceFormat);
                    Check(audioClient_->Start(), L"恢复 WASAPI 播放失败");
                    audioStarted_ = true;
                }
                PostEvent(session, MediaEventType::StateChanged);
                break;
            case Command::Type::Seek:
                PerformSeek(command.seconds, deviceFormat);
                PostEvent(session, MediaEventType::StateChanged);
                break;
            }
            if (stopRequested_.load(std::memory_order_acquire)) {
                break;
            }
        }
    }

    void FinishEnded(std::uint64_t session) {
        if (endedPosted_ || !audioStarted_) {
            return;
        }
        UINT32 padding = 0;
        Check(audioClient_->GetCurrentPadding(&padding), L"无法确认音频播放结束位置");
        UpdateCurrentTime(padding);
        if (padding != 0) {
            return;
        }
        Check(audioClient_->Stop(), L"播放结束后停止 WASAPI 失败");
        audioStarted_ = false;
        endedPosted_ = true;
        playing_.store(false, std::memory_order_release);
        paused_.store(false, std::memory_order_release);
        const double duration = duration_.load(std::memory_order_acquire);
        if (duration > 0.0) {
            currentTime_.store(duration, std::memory_order_release);
        }
        ClearSpectrum();
        PostEvent(session, MediaEventType::Ended);
    }

    void RunRender(std::uint64_t session, const std::wstring& url, const std::wstring& path,
        const DeviceFormat& deviceFormat) {
        ResetWorkerState();
        pendingUrl_ = url;
        DeviceFormat streamFormat = deviceFormat;
        bool convertFormat = false;
        const wchar_t* extension = PathFindExtensionW(path.c_str());
        if (_wcsicmp(extension, L".ogg") == 0 || _wcsicmp(extension, L".oga") == 0) {
            ConfigureOgg(path, streamFormat);
        } else {
            ConfigureReader(streamFormat);
            ReadDuration(session);
            convertFormat = true;
        }
        ConfigureAudioClient(streamFormat, convertFormat);
        FillAudio(streamFormat);
        if (playing_.load(std::memory_order_acquire)) {
            Check(audioClient_->Start(), L"启动 WASAPI 播放失败");
            audioStarted_ = true;
        }
        PostEvent(session, MediaEventType::StateChanged);

        HANDLE waitEvents[] = { controlEvent_, audioEvent_ };
        while (!stopRequested_.load(std::memory_order_acquire)) {
            const DWORD waitResult = WaitForMultipleObjects(2, waitEvents, FALSE, RenderWaitMilliseconds);
            if (waitResult == WAIT_FAILED) {
                throw WorkerError{ FormatHResult(L"等待音频事件失败",
                    HRESULT_FROM_WIN32(GetLastError())) };
            }
            if (stopRequested_.load(std::memory_order_acquire)) {
                break;
            }
            ProcessCommands(session, streamFormat);
            if (!audioStarted_) {
                continue;
            }
            FillAudio(streamFormat);
            UINT32 padding = 0;
            Check(audioClient_->GetCurrentPadding(&padding), L"无法读取播放进度");
            UpdateCurrentTime(padding);
            if (decoderEof_ && !HasPendingSamples()) {
                FinishEnded(session);
            }
        }
    }

    void CleanupRender() {
        if (audioClient_) {
            if (audioStarted_) {
                audioClient_->Stop();
                audioStarted_ = false;
            }
            audioClient_->Reset();
        }
        ReleasePendingBuffer();
        renderClient_.Reset();
        audioClient_.Reset();
        reader_.Reset();
        oggActive_ = false;
        oggReadFrame_ = 0;
        oggPcmFrames_ = 0;
        std::vector<float>().swap(oggPcm_);
        if (audioEvent_) {
            CloseHandle(audioEvent_);
            audioEvent_ = nullptr;
        }
        pendingUrl_.clear();
    }

    void RenderThreadMain(std::uint64_t session, const std::wstring& url, const std::wstring& path,
        const DeviceFormat& deviceFormat) {
        const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(comResult)) {
            loaded_.store(false, std::memory_order_release);
            playing_.store(false, std::memory_order_release);
            paused_.store(false, std::memory_order_release);
            PostEvent(session, MediaEventType::Error, FormatHResult(L"渲染线程 COM 初始化失败", comResult));
            return;
        }

        DWORD taskIndex = 0;
        HANDLE avrtHandle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
        std::wstring error;
        try {
            RunRender(session, url, path, deviceFormat);
        } catch (const WorkerError& workerError) {
            error = workerError.message;
        } catch (const std::bad_alloc&) {
            error = L"音频处理内存不足";
        } catch (...) {
            error = L"音频渲染线程发生未知错误";
        }
        CleanupRender();
        if (avrtHandle) {
            AvRevertMmThreadCharacteristics(avrtHandle);
        }
        CoUninitialize();

        if (!error.empty() && session == SessionId() &&
            !stopRequested_.load(std::memory_order_acquire)) {
            loaded_.store(false, std::memory_order_release);
            playing_.store(false, std::memory_order_release);
            paused_.store(false, std::memory_order_release);
            try {
                PostEvent(session, MediaEventType::Error, error);
            } catch (...) {
            }
        }
    }

    HWND eventWindow_ = nullptr;
    HANDLE controlEvent_ = nullptr;
    HANDLE audioEvent_ = nullptr;
    std::thread worker_;

    std::atomic<bool> shutdown_{ false };
    std::atomic<bool> stopRequested_{ false };
    std::atomic<std::uint64_t> session_{ 0 };
    std::atomic<bool> loaded_{ false };
    std::atomic<bool> playing_{ false };
    std::atomic<bool> paused_{ false };
    std::atomic<double> currentTime_{ 0.0 };
    std::atomic<double> duration_{ 0.0 };
    std::atomic<float> volume_{ 1.0f };
    std::atomic<bool> muted_{ false };

    std::mutex commandMutex_;
    std::deque<Command> commands_;
    std::mutex eventMutex_;
    std::deque<MediaEvent> events_;

    mutable std::mutex dspMutex_;
    bool equalizerEnabled_ = false;
    std::uint64_t dspGeneration_ = 1;
    std::array<float, MediaEnginePlayer::EqualizerBandCount> equalizerGains_{};
    mutable std::mutex spectrumMutex_;
    std::array<float, MediaEnginePlayer::SpectrumBandCount> spectrum_{};
    mutable std::mutex waveformMutex_;

    ComPtr<IMFSourceReader> reader_;
    bool oggActive_ = false;
    std::vector<float> oggPcm_;
    std::size_t oggPcmFrames_ = 0;
    std::size_t oggReadFrame_ = 0;
    ComPtr<IAudioClient> audioClient_;
    ComPtr<IAudioRenderClient> renderClient_;
    std::wstring pendingUrl_;
    UINT32 bufferFrames_ = 0;
    UINT32 sampleRate_ = 0;
    UINT32 channels_ = 0;
    bool audioStarted_ = false;
    bool decoderEof_ = false;
    bool endedPosted_ = false;

    ComPtr<IMFMediaBuffer> pendingBuffer_;
    BYTE* pendingData_ = nullptr;
    DWORD pendingBytes_ = 0;
    std::size_t pendingFrameOffset_ = 0;
    std::size_t pendingFrameCount_ = 0;
    LONGLONG pendingTimestamp_ = 0;
    bool hasTimeline_ = false;
    double submittedEndSeconds_ = 0.0;

    std::array<Biquad, MediaEnginePlayer::EqualizerBandCount> equalizer_{};
    std::array<std::vector<BiquadState>, MediaEnginePlayer::EqualizerBandCount> equalizerStates_{};
    std::uint64_t appliedDspGeneration_ = 0;
    std::array<float, FftSize> fftHistory_{};
    std::size_t fftWritePosition_ = 0;
    std::size_t samplesUntilSpectrum_ = SpectrumHopSize;
};

MediaMetadata MediaEnginePlayer::QueryMetadata(const std::wstring& path) {
    MediaMetadata metadata;
    ReadShellMetadata(path, metadata);

    const wchar_t* extension = PathFindExtensionW(path.c_str());
    if (_wcsicmp(extension, L".ogg") == 0 || _wcsicmp(extension, L".oga") == 0) {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (file) {
            const std::streamoff size = file.tellg();
            if (size > 0 && size <= static_cast<std::streamoff>(std::numeric_limits<int>::max())) {
                std::vector<unsigned char> bytes(static_cast<std::size_t>(size));
                file.seekg(0, std::ios::beg);
                file.read(reinterpret_cast<char*>(bytes.data()), size);
                if (file) {
                    std::size_t offset = 0;
                    if (bytes.size() >= 10 && bytes[0] == 'I' && bytes[1] == 'D' && bytes[2] == '3') {
                        const std::size_t tagSize = (static_cast<std::size_t>(bytes[6] & 0x7F) << 21) |
                            (static_cast<std::size_t>(bytes[7] & 0x7F) << 14) |
                            (static_cast<std::size_t>(bytes[8] & 0x7F) << 7) |
                            static_cast<std::size_t>(bytes[9] & 0x7F);
                        offset = 10 + tagSize + ((bytes[5] & 0x10) != 0 ? 10 : 0);
                    }
                    if (offset < bytes.size()) {
                        int vorbisError = 0;
                        stb_vorbis* vorbis = stb_vorbis_open_memory(bytes.data() + offset,
                            static_cast<int>(bytes.size() - offset), &vorbisError, nullptr);
                        if (vorbis != nullptr) {
                            ReadVorbisComments(vorbis, metadata);
                            const double seconds = stb_vorbis_stream_length_in_seconds(vorbis);
                            stb_vorbis_close(vorbis);
                            if (std::isfinite(seconds) && seconds > 0.0) {
                                metadata.durationSeconds = seconds;
                                return metadata;
                            }
                        }
                    }
                }
            }
        }
    }

    const DWORD capacity = static_cast<DWORD>(std::max<std::size_t>(4096, path.size() * 3 + 64));
    std::vector<wchar_t> urlBuffer(capacity, L'\0');
    DWORD urlLength = capacity;
    if (FAILED(UrlCreateFromPathW(path.c_str(), urlBuffer.data(), &urlLength, 0))) {
        return metadata;
    }
    ComPtr<IMFSourceReader> reader;
    if (FAILED(MFCreateSourceReaderFromURL(urlBuffer.data(), nullptr, reader.GetAddressOf()))) {
        return metadata;
    }
    PROPVARIANT value;
    PropVariantInit(&value);
    const HRESULT result = reader->GetPresentationAttribute(MediaSourceStream, MF_PD_DURATION, &value);
    double seconds = 0.0;
    if (SUCCEEDED(result)) {
        if (value.vt == VT_UI8) {
            seconds = static_cast<double>(value.uhVal.QuadPart) / HundredNanosecondsPerSecond;
        } else if (value.vt == VT_I8 && value.hVal.QuadPart > 0) {
            seconds = static_cast<double>(value.hVal.QuadPart) / HundredNanosecondsPerSecond;
        }
    }
    PropVariantClear(&value);
    metadata.durationSeconds = std::isfinite(seconds) ? std::max(0.0, seconds) : 0.0;
    return metadata;
}

double MediaEnginePlayer::QueryDuration(const std::wstring& path) {
    return QueryMetadata(path).durationSeconds;
}

MediaEnginePlayer::MediaEnginePlayer(HWND eventWindow)
    : impl_(std::make_unique<Impl>(eventWindow)) {
}

MediaEnginePlayer::~MediaEnginePlayer() = default;

bool MediaEnginePlayer::Play(const std::wstring& path, std::wstring& error) {
    return impl_->Play(path, error);
}

void MediaEnginePlayer::Pause() {
    impl_->Pause();
}

void MediaEnginePlayer::Resume() {
    impl_->Resume();
}

void MediaEnginePlayer::Stop() {
    impl_->Stop();
}

void MediaEnginePlayer::Seek(double seconds) {
    impl_->Seek(seconds);
}

void MediaEnginePlayer::SetVolume(int volume) {
    impl_->SetVolume(volume);
}

void MediaEnginePlayer::SetMuted(bool muted) {
    impl_->SetMuted(muted);
}

void MediaEnginePlayer::Shutdown() {
    impl_->Shutdown();
}

bool MediaEnginePlayer::IsLoaded() const {
    return impl_->IsLoaded();
}

bool MediaEnginePlayer::IsPlaying() const {
    return impl_->IsPlaying();
}

bool MediaEnginePlayer::IsPaused() const {
    return impl_->IsPaused();
}

double MediaEnginePlayer::CurrentTime() const {
    return impl_->CurrentTime();
}

double MediaEnginePlayer::Duration() const {
    return impl_->Duration();
}

std::uint64_t MediaEnginePlayer::SessionId() const {
    return impl_->SessionId();
}

std::vector<MediaEvent> MediaEnginePlayer::DrainEvents() {
    return impl_->DrainEvents();
}

void MediaEnginePlayer::SetEqualizerEnabled(bool enabled) {
    impl_->SetEqualizerEnabled(enabled);
}

bool MediaEnginePlayer::IsEqualizerEnabled() const {
    return impl_->IsEqualizerEnabled();
}

void MediaEnginePlayer::SetEqualizerGain(int band, float gainDb) {
    impl_->SetEqualizerGain(band, gainDb);
}

float MediaEnginePlayer::GetEqualizerGain(int band) const {
    return impl_->GetEqualizerGain(band);
}

std::array<float, MediaEnginePlayer::SpectrumBandCount> MediaEnginePlayer::GetSpectrum() const {
    return impl_->GetSpectrum();
}

std::array<float, MediaEnginePlayer::WaveformPointCount> MediaEnginePlayer::GetWaveform() const {
    return impl_->GetWaveform();
}

} // namespace lockking
