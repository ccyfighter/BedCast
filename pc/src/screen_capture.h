#pragma once
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <vector>
#include <cstdint>

// Windows 的 DPI 虚拟化会让 GetCursorInfo 返回逻辑坐标、而抓屏拿到物理像素，
// 必须在进程早期调用一次，否则高缩放比例下合成的光标位置会偏。
void EnsureBedCastDpiAwareness();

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

    // 光标合成：Windows 硬件光标不在桌面帧缓冲里，必须手动叠加后再编码。
    void EnsureCursorCanvas();
    void PrepareCursor(const uint8_t* bgra, int srcW, int srcH, int srcPitch);

    bool m_useDxgi = false;
    Microsoft::WRL::ComPtr<ID3D11Device> m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> m_duplication;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_stagingTex;
    int m_srcWidth = 0;
    int m_srcHeight = 0;
    std::vector<uint8_t> m_gdiBuffer;

    // 256x256 的临时画布，热点对齐在正中央，每帧只把光标区域拷出来参与混合。
    HDC m_cursorDC = nullptr;
    HBITMAP m_cursorBitmap = nullptr;
    uint8_t* m_cursorBits = nullptr;
    std::vector<uint8_t> m_cursorPixels;
    int m_cursorW = 0;
    int m_cursorH = 0;
    int m_cursorLeft = 0;
    int m_cursorTop = 0;
};
