#include "screen_capture.h"
#include <algorithm>
#include <cstring>

void EnsureBedCastDpiAwareness() {
    static bool done = false;
    if (done) return;
    done = true;

    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;

    // PER_MONITOR_AWARE_V2 = -4。用 void* 签名避免依赖旧 SDK 的类型定义。
    using SetCtxFn = BOOL(WINAPI*)(void*);
    auto setCtx = reinterpret_cast<SetCtxFn>(GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
    if (setCtx) {
        setCtx(reinterpret_cast<void*>(static_cast<intptr_t>(-4)));
        return;
    }

    using SetAwareFn = BOOL(WINAPI*)();
    auto setAware = reinterpret_cast<SetAwareFn>(GetProcAddress(user32, "SetProcessDPIAware"));
    if (setAware) setAware();
}

ScreenCapture::~ScreenCapture() {
    Shutdown();
}

bool ScreenCapture::Init() {
    EnsureBedCastDpiAwareness();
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

    if (m_cursorBitmap) {
        DeleteObject(m_cursorBitmap);
        m_cursorBitmap = nullptr;
    }
    if (m_cursorDC) {
        DeleteDC(m_cursorDC);
        m_cursorDC = nullptr;
    }
    m_cursorBits = nullptr;
    m_cursorPixels.clear();
    m_cursorW = 0;
    m_cursorH = 0;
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

void ScreenCapture::EnsureCursorCanvas() {
    if (m_cursorDC && m_cursorBits) return;

    HDC screen = GetDC(nullptr);
    m_cursorDC = CreateCompatibleDC(screen);
    if (!m_cursorDC) {
        ReleaseDC(nullptr, screen);
        return;
    }

    constexpr int CANVAS = 256;
    BITMAPINFOHEADER bi = {};
    bi.biSize = sizeof(BITMAPINFOHEADER);
    bi.biWidth = CANVAS;
    bi.biHeight = -CANVAS;
    bi.biPlanes = 1;
    bi.biBitCount = 32;
    bi.biCompression = BI_RGB;

    m_cursorBitmap = CreateDIBSection(
        m_cursorDC, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS,
        reinterpret_cast<void**>(&m_cursorBits), nullptr, 0);

    if (m_cursorBitmap) {
        SelectObject(m_cursorDC, m_cursorBitmap);
    } else {
        DeleteDC(m_cursorDC);
        m_cursorDC = nullptr;
        m_cursorBits = nullptr;
    }
    ReleaseDC(nullptr, screen);
}

void ScreenCapture::PrepareCursor(const uint8_t* bgra, int srcW, int srcH, int srcPitch) {
    m_cursorW = 0;
    m_cursorH = 0;
    m_cursorPixels.clear();

    CURSORINFO ci = {};
    ci.cbSize = sizeof(ci);
    if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING) || ci.hCursor == nullptr) {
        return;
    }

    ICONINFO ii = {};
    if (!GetIconInfo(ci.hCursor, &ii)) return;
    const int hotX = ii.xHotspot;
    const int hotY = ii.yHotspot;
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    if (ii.hbmColor) DeleteObject(ii.hbmColor);

    int cw = GetSystemMetrics(SM_CXCURSOR);
    int ch = GetSystemMetrics(SM_CYCURSOR);
    if (cw <= 0 || ch <= 0) return;
    cw = std::min(cw, 128);
    ch = std::min(ch, 128);

    const int left = ci.ptScreenPos.x - hotX;
    const int top = ci.ptScreenPos.y - hotY;
    int x0 = std::max(left, 0);
    int y0 = std::max(top, 0);
    const int x1 = std::min(left + cw, srcW);
    const int y1 = std::min(top + ch, srcH);
    if (x1 <= x0 || y1 <= y0) return;
    const int w = x1 - x0;
    const int h = y1 - y0;

    EnsureCursorCanvas();
    if (!m_cursorDC || !m_cursorBits) return;

    constexpr int CANVAS = 256;

    // 先把该区域的真实画面拷进画布，GDI 直接把光标合成到背景上，
    // 这样不依赖 DrawIconEx 在 DIBSection 上是否保留 alpha。
    for (int y = 0; y < h; ++y) {
        std::memcpy(
            m_cursorBits + static_cast<size_t>(y) * CANVAS * 4,
            bgra + static_cast<size_t>(y0 + y) * srcPitch + static_cast<size_t>(x0) * 4,
            static_cast<size_t>(w) * 4);
    }

    // 画布原点对应屏幕 (x0,y0)，图标左上角应落在 (left,top)。
    DrawIconEx(m_cursorDC, left - x0, top - y0, ci.hCursor, 0, 0, 0, nullptr, DI_NORMAL);

    m_cursorPixels.resize(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        std::memcpy(
            m_cursorPixels.data() + static_cast<size_t>(y) * w * 4,
            m_cursorBits + static_cast<size_t>(y) * CANVAS * 4,
            static_cast<size_t>(w) * 4);
    }

    m_cursorW = w;
    m_cursorH = h;
    m_cursorLeft = x0;
    m_cursorTop = y0;
}

void ScreenCapture::ConvertBGRAToNV12(const uint8_t* bgra, int srcW, int srcH, int srcPitch,
                                      uint8_t* nv12, int dstW, int dstH) {
    PrepareCursor(bgra, srcW, srcH, srcPitch);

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

            if (m_cursorW > 0 && sx >= m_cursorLeft && sx < m_cursorLeft + m_cursorW &&
                sy >= m_cursorTop && sy < m_cursorTop + m_cursorH) {
                int lx = sx - m_cursorLeft;
                int ly = sy - m_cursorTop;
                const uint8_t* cp = m_cursorPixels.data() +
                    (static_cast<size_t>(ly) * m_cursorW + lx) * 4;
                r = cp[2];
                g = cp[1];
                b = cp[0];
            }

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
