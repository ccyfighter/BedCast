#pragma once
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <vector>
#include <cstdint>

enum class CaptureStatus {
    Ok,
    NoChange,
    Error
};

class ScreenCapture {
public:
    ScreenCapture() = default;
    ~ScreenCapture();

    bool Init();
    void Shutdown();

    CaptureStatus CaptureNV12(int outWidth, int outHeight, std::vector<uint8_t>& nv12Buffer);

private:
    bool InitDXGI();
    CaptureStatus CaptureDXGI(int outWidth, int outHeight, std::vector<uint8_t>& nv12Buffer);
    CaptureStatus CaptureGDI(int outWidth, int outHeight, std::vector<uint8_t>& nv12Buffer);
    void ConvertBGRAToNV12(const uint8_t* bgra, int srcW, int srcH, int srcPitch,
                           uint8_t* nv12, int dstW, int dstH);

    bool m_useDxgi = false;
    Microsoft::WRL::ComPtr<ID3D11Device> m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> m_duplication;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_stagingTex;
    int m_srcWidth = 0;
    int m_srcHeight = 0;
    std::vector<uint8_t> m_gdiBuffer;
};
