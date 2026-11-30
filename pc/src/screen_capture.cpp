#include "screen_capture.h"
#include <algorithm>
#include <cstring>

ScreenCapture::~ScreenCapture() {
    Shutdown();
}

bool ScreenCapture::Init() {
    Shutdown();
    if (InitDXGI()) {
        m_useDxgi = true;
        return true;
    }
    m_useDxgi = false;
    m_srcWidth = GetSystemMetrics(SM_CXSCREEN);
    m_srcHeight = GetSystemMetrics(SM_CYSCREEN);
    return (m_srcWidth > 0 && m_srcHeight > 0);
}

void ScreenCapture::Shutdown() {
    m_duplication.Reset();
    m_stagingTex.Reset();
    m_context.Reset();
    m_device.Reset();
    m_gdiBuffer.clear();
}

bool ScreenCapture::InitDXGI() {
    D3D_FEATURE_LEVEL featureLevel;
    HRESULT hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION,
        &m_device, &featureLevel, &m_context);
    if (FAILED(hr)) return false;

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(m_device.As(&dxgiDevice))) return false;

    Microsoft::WRL::ComPtr<IDXGIAdapter> dxgiAdapter;
    if (FAILED(dxgiDevice->GetAdapter(&dxgiAdapter))) return false;

    Microsoft::WRL::ComPtr<IDXGIOutput> dxgiOutput;
    if (FAILED(dxgiAdapter->EnumOutputs(0, &dxgiOutput))) return false;

    Microsoft::WRL::ComPtr<IDXGIOutput1> dxgiOutput1;
    if (FAILED(dxgiOutput.As(&dxgiOutput1))) return false;

    hr = dxgiOutput1->DuplicateOutput(m_device.Get(), &m_duplication);
    if (FAILED(hr)) return false;

    DXGI_OUTDUPL_DESC duplDesc;
    m_duplication->GetDesc(&duplDesc);
    m_srcWidth = static_cast<int>(duplDesc.ModeDesc.Width);
    m_srcHeight = static_cast<int>(duplDesc.ModeDesc.Height);

    D3D11_TEXTURE2D_DESC texDesc = {};
    texDesc.Width = m_srcWidth;
    texDesc.Height = m_srcHeight;
    texDesc.MipLevels = 1;
    texDesc.ArraySize = 1;
    texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    texDesc.SampleDesc.Count = 1;
    texDesc.Usage = D3D11_USAGE_STAGING;
    texDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    hr = m_device->CreateTexture2D(&texDesc, nullptr, &m_stagingTex);
    return SUCCEEDED(hr);
}

CaptureStatus ScreenCapture::CaptureNV12(int outWidth, int outHeight, std::vector<uint8_t>& nv12Buffer) {
    nv12Buffer.resize(static_cast<size_t>(outWidth) * outHeight * 3 / 2);
    if (m_useDxgi) {
        CaptureStatus st = CaptureDXGI(outWidth, outHeight, nv12Buffer);
        if (st == CaptureStatus::Error) {
            Init();
        }
        return st;
    }
    return CaptureGDI(outWidth, outHeight, nv12Buffer);
}

CaptureStatus ScreenCapture::CaptureDXGI(int outWidth, int outHeight, std::vector<uint8_t>& nv12Buffer) {
    if (!m_duplication) return CaptureStatus::Error;

    DXGI_OUTDUPL_FRAME_INFO frameInfo = {};
    Microsoft::WRL::ComPtr<IDXGIResource> desktopResource;
    HRESULT hr = m_duplication->AcquireNextFrame(16, &frameInfo, &desktopResource);

    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        return CaptureStatus::NoChange;
    }
    if (FAILED(hr)) {
        return CaptureStatus::Error;
    }

    Microsoft::WRL::ComPtr<ID3D11Texture2D> desktopTex;
    hr = desktopResource.As(&desktopTex);
    if (SUCCEEDED(hr)) {
        m_context->CopyResource(m_stagingTex.Get(), desktopTex.Get());
    }
    m_duplication->ReleaseFrame();

    if (FAILED(hr)) return CaptureStatus::Error;

    D3D11_MAPPED_SUBRESOURCE mapped = {};
    hr = m_context->Map(m_stagingTex.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) return CaptureStatus::Error;

    ConvertBGRAToNV12(
        static_cast<const uint8_t*>(mapped.pData),
        m_srcWidth, m_srcHeight, static_cast<int>(mapped.RowPitch),
        nv12Buffer.data(), outWidth, outHeight);

    m_context->Unmap(m_stagingTex.Get(), 0);
    return CaptureStatus::Ok;
}

CaptureStatus ScreenCapture::CaptureGDI(int outWidth, int outHeight, std::vector<uint8_t>& nv12Buffer) {
    int w = GetSystemMetrics(SM_CXSCREEN);
    int h = GetSystemMetrics(SM_CYSCREEN);
    if (w <= 0 || h <= 0) return CaptureStatus::Error;

    m_gdiBuffer.resize(static_cast<size_t>(w) * h * 4);
    HDC hScreen = GetDC(nullptr);
    HDC hMem = CreateCompatibleDC(hScreen);
    HBITMAP hBmp = CreateCompatibleBitmap(hScreen, w, h);
    HGDIOBJ oldObj = SelectObject(hMem, hBmp);

    BitBlt(hMem, 0, 0, w, h, hScreen, 0, 0, SRCCOPY);

    BITMAPINFOHEADER bi = {};
    bi.biSize = sizeof(BITMAPINFOHEADER);
    bi.biWidth = w;
    bi.biHeight = -h;
    bi.biPlanes = 1;
    bi.biBitCount = 32;
    bi.biCompression = BI_RGB;

    GetDIBits(hMem, hBmp, 0, h, m_gdiBuffer.data(), reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS);

    SelectObject(hMem, oldObj);
    DeleteObject(hBmp);
    DeleteDC(hMem);
    ReleaseDC(nullptr, hScreen);

    ConvertBGRAToNV12(m_gdiBuffer.data(), w, h, w * 4, nv12Buffer.data(), outWidth, outHeight);
    return CaptureStatus::Ok;
}

void ScreenCapture::ConvertBGRAToNV12(const uint8_t* bgra, int srcW, int srcH, int srcPitch,
                                      uint8_t* nv12, int dstW, int dstH) {
    uint8_t* yPlane = nv12;
    uint8_t* uvPlane = nv12 + dstW * dstH;

    for (int dy = 0; dy < dstH; ++dy) {
        int sy = (dy * srcH) / dstH;
        const uint8_t* srcRow = bgra + sy * srcPitch;
        uint8_t* yRow = yPlane + dy * dstW;
        bool isEvenRow = ((dy & 1) == 0);
        uint8_t* uvRow = isEvenRow ? (uvPlane + (dy / 2) * dstW) : nullptr;

        for (int dx = 0; dx < dstW; ++dx) {
            int sx = (dx * srcW) / dstW;
            const uint8_t* px = srcRow + sx * 4;
            int b = px[0];
            int g = px[1];
            int r = px[2];

            int y = ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16;
            yRow[dx] = static_cast<uint8_t>(std::clamp(y, 0, 255));

            if (isEvenRow && ((dx & 1) == 0)) {
                int u = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
                int v = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
                uvRow[dx]     = static_cast<uint8_t>(std::clamp(u, 0, 255));
                uvRow[dx + 1] = static_cast<uint8_t>(std::clamp(v, 0, 255));
            }
        }
    }
}
