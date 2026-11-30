#pragma once
#include <atomic>
#include <thread>
#include <functional>
#include <cstdint>

class AudioCapture {
public:
    using AudioCallback = std::function<void(const uint8_t* pcmData, size_t byteLen)>;

    AudioCapture() = default;
    ~AudioCapture();

    bool Start(AudioCallback cb);
    void Stop();

private:
    void CaptureLoop();

    std::atomic<bool> m_running{false};
    std::thread m_thread;
    AudioCallback m_callback;
};
