#include "audio_capture.h"
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <wrl/client.h>
#include <vector>
#include <algorithm>
#include <cmath>

AudioCapture::~AudioCapture() {
    Stop();
}

bool AudioCapture::Start(AudioCallback cb) {
    Stop();
    m_callback = std::move(cb);
    m_running = true;
    m_thread = std::thread(&AudioCapture::CaptureLoop, this);
    return true;
}

void AudioCapture::Stop() {
    m_running = false;
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

void AudioCapture::CaptureLoop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&enumerator)))) {
        CoUninitialize();
        return;
    }

    Microsoft::WRL::ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device))) {
        CoUninitialize();
        return;
    }

    Microsoft::WRL::ComPtr<IAudioClient> audioClient;
    if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &audioClient))) {
        CoUninitialize();
        return;
    }

    WAVEFORMATEX* pwfx = nullptr;
    if (FAILED(audioClient->GetMixFormat(&pwfx))) {
        CoUninitialize();
        return;
    }

    bool isFloat = false;
    if (pwfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        isFloat = true;
    } else if (pwfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        auto* wfex = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(pwfx);
        if (IsEqualGUID(wfex->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) {
            isFloat = true;
        }
    }

    int srcRate = static_cast<int>(pwfx->nSamplesPerSec);
    int srcChannels = static_cast<int>(pwfx->nChannels);

    HRESULT hr = audioClient->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK,
        100000, 0, pwfx, nullptr);
    CoTaskMemFree(pwfx);

    if (FAILED(hr)) {
        CoUninitialize();
        return;
    }

    Microsoft::WRL::ComPtr<IAudioCaptureClient> captureClient;
    if (FAILED(audioClient->GetService(IID_PPV_ARGS(&captureClient)))) {
        CoUninitialize();
        return;
    }

    if (FAILED(audioClient->Start())) {
        CoUninitialize();
        return;
    }

    constexpr int TARGET_RATE = 48000;
    constexpr size_t PACKET_SAMPLES = 240 * 2;
    std::vector<int16_t> accumBuffer;
    accumBuffer.reserve(PACKET_SAMPLES * 4);
    double resamplePos = 0.0;
    double step = static_cast<double>(srcRate) / static_cast<double>(TARGET_RATE);

    while (m_running) {
        UINT32 packetLength = 0;
        if (FAILED(captureClient->GetNextPacketSize(&packetLength))) break;

        if (packetLength == 0) {
            Sleep(3);
            continue;
        }

        BYTE* pData = nullptr;
        UINT32 numFrames = 0;
        DWORD flags = 0;
        hr = captureClient->GetBuffer(&pData, &numFrames, &flags, nullptr, nullptr);
        if (FAILED(hr)) break;

        if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) == 0 && numFrames > 0 && pData != nullptr) {
            auto getSample = [&](UINT32 frameIdx, int ch) -> float {
                int c = std::min(ch, srcChannels - 1);
                if (isFloat) {
                    const float* fPtr = reinterpret_cast<const float*>(pData);
                    return fPtr[frameIdx * srcChannels + c];
                } else {
                    const int16_t* iPtr = reinterpret_cast<const int16_t*>(pData);
                    return iPtr[frameIdx * srcChannels + c] / 32768.0f;
                }
            };

            while (resamplePos < static_cast<double>(numFrames)) {
                UINT32 idx0 = static_cast<UINT32>(resamplePos);
                UINT32 idx1 = std::min(idx0 + 1, numFrames - 1);
                float frac = static_cast<float>(resamplePos - idx0);

                for (int ch = 0; ch < 2; ++ch) {
                    float s0 = getSample(idx0, ch);
                    float s1 = getSample(idx1, ch);
                    float val = std::clamp(s0 + (s1 - s0) * frac, -1.0f, 1.0f);
                    accumBuffer.push_back(static_cast<int16_t>(val * 32767.0f));
                }
                resamplePos += step;
            }
            resamplePos -= static_cast<double>(numFrames);
            if (resamplePos < 0.0) resamplePos = 0.0;

            size_t offset = 0;
            while (accumBuffer.size() - offset >= PACKET_SAMPLES) {
                if (m_callback) {
                    m_callback(reinterpret_cast<const uint8_t*>(accumBuffer.data() + offset),
                               PACKET_SAMPLES * sizeof(int16_t));
                }
                offset += PACKET_SAMPLES;
            }
            if (offset > 0) {
                accumBuffer.erase(accumBuffer.begin(), accumBuffer.begin() + offset);
            }
        }

        captureClient->ReleaseBuffer(numFrames);
    }

    audioClient->Stop();
    CoUninitialize();
}
