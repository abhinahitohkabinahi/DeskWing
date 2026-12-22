#include "audio_capture.hpp"
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <ksmedia.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace tabdisplay::host {

AudioLoopbackCapture::~AudioLoopbackCapture() {
    Stop();
}

bool AudioLoopbackCapture::Start(FrameCallback onPcm) {
    if (m_running.exchange(true)) return true;
    m_sampleRate = 48000;
    m_channels = 2;
    m_thread = std::thread(&AudioLoopbackCapture::RunLoop, this, std::move(onPcm));
    return true;
}

void AudioLoopbackCapture::Stop() {
    if (!m_running.exchange(false)) return;
    if (m_thread.joinable()) m_thread.join();
}

void AudioLoopbackCapture::RunLoop(FrameCallback onPcm) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
        CoUninitialize();
        return;
    }

    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device))) {
        CoUninitialize();
        return;
    }

    ComPtr<IAudioClient> client;
    if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf())))) {
        CoUninitialize();
        return;
    }

    WAVEFORMATEX targetFmt{};
    targetFmt.wFormatTag = WAVE_FORMAT_PCM;
    targetFmt.nChannels = 2;
    targetFmt.nSamplesPerSec = 48000;
    targetFmt.wBitsPerSample = 16;
    targetFmt.nBlockAlign = 4;
    targetFmt.nAvgBytesPerSec = 48000 * 4;

    bool isFloat = false;
    UINT32 srcChannels = 2;
    WAVEFORMATEX* mixFmt = nullptr;

    DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200000, 0, &targetFmt, nullptr);
    if (FAILED(hr)) {
        if (FAILED(client->GetMixFormat(&mixFmt)) || !mixFmt) {
            CoUninitialize();
            return;
        }
        m_sampleRate = mixFmt->nSamplesPerSec;
        srcChannels = mixFmt->nChannels;
        m_channels = static_cast<uint16_t>(std::min<UINT32>(2, srcChannels));
        if (mixFmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
            isFloat = true;
        } else if (mixFmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mixFmt->cbSize >= 22) {
            auto* ext = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mixFmt);
            isFloat = IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != FALSE;
        }
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 200000, 0, mixFmt, nullptr);
        CoTaskMemFree(mixFmt);
        if (FAILED(hr)) {
            CoUninitialize();
            return;
        }
    }

    ComPtr<IAudioCaptureClient> cap;
    if (FAILED(client->GetService(IID_PPV_ARGS(&cap)))) {
        CoUninitialize();
        return;
    }

    if (FAILED(client->Start())) {
        CoUninitialize();
        return;
    }

    std::vector<int16_t> pcmBuf;
    while (m_running.load()) {
        Sleep(10);
        UINT32 packetFrames = 0;
        while (SUCCEEDED(cap->GetNextPacketSize(&packetFrames)) && packetFrames > 0) {
            BYTE* data = nullptr;
            UINT32 numFrames = 0;
            DWORD bufFlags = 0;
            if (FAILED(cap->GetBuffer(&data, &numFrames, &bufFlags, nullptr, nullptr))) break;

            if (numFrames > 0 && onPcm) {
                if (bufFlags & AUDCLNT_BUFFERFLAGS_SILENT) {
                    // Skip silent packets to save bandwidth
                } else if (!isFloat && srcChannels == 2) {
                    onPcm(data, static_cast<size_t>(numFrames) * 4);
                } else if (isFloat) {
                    const float* f = reinterpret_cast<const float*>(data);
                    pcmBuf.resize(static_cast<size_t>(numFrames) * m_channels);
                    for (UINT32 i = 0; i < numFrames; ++i) {
                        for (uint16_t c = 0; c < m_channels; ++c) {
                            float s = f[i * srcChannels + c];
                            s = std::clamp(s, -1.0f, 1.0f);
                            pcmBuf[i * m_channels + c] = static_cast<int16_t>(s * 32767.0f);
                        }
                    }
                    onPcm(reinterpret_cast<const uint8_t*>(pcmBuf.data()), pcmBuf.size() * sizeof(int16_t));
                }
            }
            cap->ReleaseBuffer(numFrames);
        }
    }

    client->Stop();
    CoUninitialize();
}

} // namespace tabdisplay::host
