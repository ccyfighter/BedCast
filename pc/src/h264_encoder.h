#pragma once
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <codecapi.h>
#define CodecAPIEventData CodecAPIEventData_BedCastCompat
#include <icodecapi.h>
#undef CodecAPIEventData
#include <wrl/client.h>
#include <vector>
#include <cstdint>

class H264Encoder {
public:
    H264Encoder() = default;
    ~H264Encoder();

    bool Init(int width, int height, int fps, int bitrateKbps);
    void Shutdown();
    void RequestKeyFrame();

    bool EncodeNV12(const std::vector<uint8_t>& nv12Data, int64_t timestamp100ns,
                    std::vector<uint8_t>& outH264, bool& outIsKeyFrame);

private:
    int m_width = 0;
    int m_height = 0;
    int m_fps = 30;
    bool m_mfStarted = false;
    bool m_forceKeyFrame = true;

    Microsoft::WRL::ComPtr<IMFTransform> m_encoder;
    Microsoft::WRL::ComPtr<ICodecAPI> m_codecApi;
};
