#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>
#include <vector>

namespace tabdisplay::host {

class AudioLoopbackCapture {
public:
    using FrameCallback = std::function<void(const uint8_t* pcmBytes, size_t byteLen)>;

    AudioLoopbackCapture() = default;
    ~AudioLoopbackCapture();

    bool Start(FrameCallback onPcm);
    void Stop();

    uint32_t SampleRate() const { return m_sampleRate; }
    uint16_t Channels() const { return m_channels; }
    uint16_t BitsPerSample() const { return 16; }

private:
    void RunLoop(FrameCallback onPcm);

    std::atomic<bool> m_running{ false };
    std::thread m_thread;
    uint32_t m_sampleRate = 48000;
    uint16_t m_channels = 2;
};

} // namespace tabdisplay::host
