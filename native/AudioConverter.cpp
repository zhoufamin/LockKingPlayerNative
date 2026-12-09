#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WINVER
#define WINVER _WIN32_WINNT
#endif

#include "AudioConverter.h"

#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mfreadwrite.h>
#include <propvarutil.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

namespace lockking {

using Microsoft::WRL::ComPtr;

namespace {

constexpr DWORD FirstAudioStream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);

std::wstring HrToString(HRESULT hr) {
    wchar_t buffer[32];
    std::swprintf(buffer, 32, L"0x%08X", static_cast<unsigned>(hr));
    return std::wstring(buffer);
}

GUID SubtypeForFormat(ConvertFormat format) {
    switch (format) {
    case ConvertFormat::Mp3: return MFAudioFormat_MP3;
    case ConvertFormat::Wav: return MFAudioFormat_PCM;
    case ConvertFormat::Wma: return MFAudioFormat_WMAudioV9;
    case ConvertFormat::M4a: return MFAudioFormat_AAC;
    }
    return MFAudioFormat_PCM;
}

HRESULT BuildPcmType(const ComPtr<IMFMediaType>& native, ComPtr<IMFMediaType>& pcm) {
    UINT32 channels = 2;
    UINT32 sampleRate = 44100;
    if (native) {
        native->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
        native->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sampleRate);
    }
    if (channels == 0) channels = 2;
    if (sampleRate == 0) sampleRate = 44100;

    HRESULT hr = MFCreateMediaType(&pcm);
    if (FAILED(hr)) {
        return hr;
    }
    pcm->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    pcm->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    pcm->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels);
    pcm->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, sampleRate);
    pcm->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    pcm->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, channels * 2);
    pcm->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, sampleRate * channels * 2);
    return S_OK;
}

// 手动构造压缩输出类型：通道/采样率沿用源，码率使用用户选择的 kbps。
HRESULT BuildCompressedOutputType(const ComPtr<IMFMediaType>& native, ConvertFormat format,
    int bitrateKbps, ComPtr<IMFMediaType>& outType) {
    UINT32 channels = 2;
    UINT32 sampleRate = 44100;
    if (native) {
        native->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
        native->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sampleRate);
    }
    if (channels == 0) channels = 2;
    if (sampleRate == 0) sampleRate = 44100;

    // 码率限制在常见编码器支持的范围内，避免配置被拒绝。
    const int clampedKbps = (std::clamp)(bitrateKbps, 32, 320);
    const UINT32 bytesPerSecond = static_cast<UINT32>(clampedKbps) * 1000u / 8u;

    HRESULT hr = MFCreateMediaType(&outType);
    if (FAILED(hr)) {
        return hr;
    }
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    outType->SetGUID(MF_MT_SUBTYPE, SubtypeForFormat(format));
    outType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels);
    outType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, sampleRate);
    outType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, bytesPerSecond);
    if (format == ConvertFormat::M4a) {
        // MP4 容器内的原始 AAC 载荷。
        outType->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
    }
    return S_OK;
}

} // namespace

const std::vector<ConvertFormatInfo>& ConvertFormatList() {
    static const std::vector<ConvertFormatInfo> list = {
        { ConvertFormat::Mp3, L"MP3（.mp3）", L"mp3" },
        { ConvertFormat::Wav, L"WAV 无损（.wav）", L"wav" },
        { ConvertFormat::Wma, L"WMA（.wma）", L"wma" },
        { ConvertFormat::M4a, L"M4A / AAC（.m4a）", L"m4a" },
    };
    return list;
}

std::wstring ConvertExtension(ConvertFormat format) {
    for (const auto& info : ConvertFormatList()) {
        if (info.format == format) {
            return info.extension;
        }
    }
    return L"mp3";
}

bool ConvertAudioFile(const std::wstring& inputPath,
                      const std::wstring& outputPath,
                      ConvertFormat format,
                      int bitrateKbps,
                      std::atomic<bool>& cancel,
                      const std::function<void(double fileProgress)>& progress,
                      std::wstring& error) {
    error.clear();

    const HRESULT startup = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    if (FAILED(startup)) {
        error = L"无法初始化 Media Foundation（" + HrToString(startup) + L"）";
        return false;
    }
    struct MfShutdownGuard {
        ~MfShutdownGuard() { MFShutdown(); }
    } shutdownGuard;

    ComPtr<IMFSourceReader> reader;
    HRESULT hr = MFCreateSourceReaderFromURL(inputPath.c_str(), nullptr, &reader);
    if (FAILED(hr)) {
        error = L"无法打开源文件（" + HrToString(hr) + L"）";
        return false;
    }

    // 只读取音频流。
    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    reader->SetStreamSelection(FirstAudioStream, TRUE);

    ComPtr<IMFMediaType> nativeType;
    hr = reader->GetCurrentMediaType(FirstAudioStream, &nativeType);
    if (FAILED(hr) || nativeType == nullptr) {
        error = L"文件中没有可读取的音频流。";
        return false;
    }

    // 让 Source Reader 输出 PCM，统一解码到 PCM 再交给 Sink Writer 编码。
    ComPtr<IMFMediaType> pcmType;
    hr = BuildPcmType(nativeType, pcmType);
    if (FAILED(hr)) {
        error = L"准备解码格式失败（" + HrToString(hr) + L"）";
        return false;
    }
    hr = reader->SetCurrentMediaType(FirstAudioStream, 0, pcmType.Get());
    if (FAILED(hr)) {
        error = L"该音频格式无法解码（" + HrToString(hr) + L"）";
        return false;
    }

    // 总时长，用于进度计算。
    UINT64 duration100Ns = 0;
    PROPVARIANT var;
    PropVariantInit(&var);
    if (SUCCEEDED(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE),
            MF_PD_DURATION, &var)) && var.vt == VT_UI8) {
        duration100Ns = var.uhVal.QuadPart;
    }
    PropVariantClear(&var);

    // 构造输出媒体类型。
    ComPtr<IMFMediaType> outputType;
    if (format == ConvertFormat::Wav) {
        hr = BuildPcmType(nativeType, outputType);
        if (FAILED(hr)) {
            error = L"准备 WAV 输出格式失败（" + HrToString(hr) + L"）";
            return false;
        }
    } else {
        hr = BuildCompressedOutputType(nativeType, format, bitrateKbps, outputType);
        if (FAILED(hr) || outputType == nullptr) {
            error = L"当前系统不支持编码为该格式（" + HrToString(hr) + L"）。"
                L"MP3 编码需要 Windows 8 或更高版本。";
            return false;
        }
    }

    ComPtr<IMFSinkWriter> sink;
    hr = MFCreateSinkWriterFromURL(outputPath.c_str(), nullptr, nullptr, &sink);
    if (FAILED(hr)) {
        error = L"无法创建输出文件，请检查文件夹是否可写（" + HrToString(hr) + L"）";
        return false;
    }

    DWORD streamIndex = 0;
    hr = sink->AddStream(outputType.Get(), &streamIndex);
    if (FAILED(hr)) {
        error = L"无法配置输出流（" + HrToString(hr) + L"）";
        return false;
    }
    hr = sink->SetInputMediaType(streamIndex, pcmType.Get(), nullptr);
    if (FAILED(hr)) {
        error = L"无法配置编码器输入（" + HrToString(hr) + L"）";
        return false;
    }

    hr = sink->BeginWriting();
    if (FAILED(hr)) {
        error = L"无法开始写入（" + HrToString(hr) + L"）";
        return false;
    }

    int lastPercent = -1;
    while (true) {
        if (cancel.load()) {
            error = L"已取消";
            sink->Finalize();
            return false;
        }

        DWORD actualStream = 0;
        DWORD flags = 0;
        LONGLONG timestamp = 0;
        ComPtr<IMFSample> sample;
        hr = reader->ReadSample(FirstAudioStream, 0, &actualStream, &flags, &timestamp, &sample);
        if (FAILED(hr)) {
            error = L"读取音频数据失败（" + HrToString(hr) + L"）";
            break;
        }
        if (sample) {
            hr = sink->WriteSample(streamIndex, sample.Get());
            if (FAILED(hr)) {
                error = L"写入输出数据失败（" + HrToString(hr) + L"）";
                break;
            }
            if (progress && duration100Ns > 0) {
                double ratio = static_cast<double>(timestamp) / static_cast<double>(duration100Ns);
                ratio = std::clamp(ratio, 0.0, 1.0);
                const int percent = static_cast<int>(ratio * 100.0);
                if (percent != lastPercent) {
                    lastPercent = percent;
                    progress(ratio);
                }
            }
        }
        // 最后一个样本可能与流结束标志同次返回，必须先写入再结束。
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
            break;
        }
    }

    if (error.empty()) {
        hr = sink->Finalize();
        if (FAILED(hr)) {
            error = L"结束写入失败（" + HrToString(hr) + L"）";
            return false;
        }
        return true;
    }
    // 出错时尽量收尾，避免文件损坏。
    sink->Finalize();
    return false;
}

} // namespace lockking
