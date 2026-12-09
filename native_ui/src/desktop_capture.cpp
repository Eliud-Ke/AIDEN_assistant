#include "desktop_capture.h"

#include <algorithm>

using Microsoft::WRL::ComPtr;

void DesktopCapture::releaseGdiResources() {
    if (m_gdiMemDC) {
        if (m_gdiOldObj) {
            SelectObject(m_gdiMemDC, m_gdiOldObj);
            m_gdiOldObj = nullptr;
        }
        DeleteDC(m_gdiMemDC);
        m_gdiMemDC = nullptr;
    }
    if (m_gdiBitmap) {
        DeleteObject(m_gdiBitmap);
        m_gdiBitmap = nullptr;
    }
    m_gdiBits = nullptr;
    m_gdiW = 0;
    m_gdiH = 0;
}

void DesktopCapture::release() {
    m_duplication.Reset();
    m_cachedDesktopSRV.Reset();
    m_cachedDesktopTex.Reset();
    m_cachedDesc = {};
    m_monitor = nullptr;
    m_hasValidFrame = false;
    m_outputDesktopRect = {};
    releaseGdiResources();
}

bool DesktopCapture::ensureCachedTexture(ID3D11Device* device, UINT width, UINT height, DXGI_FORMAT fmt) {
    if (!device || width == 0 || height == 0) return false;
    if (m_cachedDesktopTex && m_cachedDesktopSRV &&
        m_cachedDesc.Width == width && m_cachedDesc.Height == height && m_cachedDesc.Format == fmt) {
        return true;
    }

    m_cachedDesktopSRV.Reset();
    m_cachedDesktopTex.Reset();

    m_cachedDesc = {};
    m_cachedDesc.Width = width;
    m_cachedDesc.Height = height;
    m_cachedDesc.MipLevels = 1;
    m_cachedDesc.ArraySize = 1;
    m_cachedDesc.Format = fmt;
    m_cachedDesc.SampleDesc = { 1, 0 };
    m_cachedDesc.Usage = D3D11_USAGE_DEFAULT;
    m_cachedDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    if (FAILED(device->CreateTexture2D(&m_cachedDesc, nullptr, &m_cachedDesktopTex))) {
        return false;
    }
    if (FAILED(device->CreateShaderResourceView(m_cachedDesktopTex.Get(), nullptr, &m_cachedDesktopSRV))) {
        m_cachedDesktopTex.Reset();
        return false;
    }
    return true;
}

bool DesktopCapture::initForMonitor(ID3D11Device* device, HMONITOR monitor) {
    if (!device) return false;
    if (m_duplication && m_monitor == monitor) {
        return true;
    }

    m_duplication.Reset();
    m_hasValidFrame = false;

    ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgiDevice)))) {
        return false;
    }

    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgiDevice->GetAdapter(&adapter))) {
        return false;
    }

    ComPtr<IDXGIOutput> matchedOutput;
    DXGI_OUTPUT_DESC matchedDesc{};

    for (UINT idx = 0;; ++idx) {
        ComPtr<IDXGIOutput> output;
        if (adapter->EnumOutputs(idx, &output) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        DXGI_OUTPUT_DESC desc{};
        if (SUCCEEDED(output->GetDesc(&desc))) {
            if (!matchedOutput) {
                matchedOutput = output;
                matchedDesc = desc;
            }
            if (monitor != nullptr && desc.Monitor == monitor) {
                matchedOutput = output;
                matchedDesc = desc;
                break;
            }
        }
    }

    if (!matchedOutput) {
        return false;
    }

    ComPtr<IDXGIOutput1> output1;
    if (FAILED(matchedOutput.As(&output1))) {
        return false;
    }

    m_outputDesktopRect = matchedDesc.DesktopCoordinates;
    m_monitor = matchedDesc.Monitor;

    HRESULT hr = output1->DuplicateOutput(device, &m_duplication);
    if (FAILED(hr)) {
        m_lastRetryTick = GetTickCount64();
        return false;
    }

    return true;
}

bool DesktopCapture::captureViaGDI(ID3D11Device* device, ID3D11DeviceContext* ctx, HMONITOR monitor) {
    if (!device || !ctx) return false;

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (monitor && GetMonitorInfoW(monitor, &mi)) {
        m_outputDesktopRect = mi.rcMonitor;
        m_monitor = monitor;
    } else {
        m_outputDesktopRect = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    }

    int w = m_outputDesktopRect.right - m_outputDesktopRect.left;
    int h = m_outputDesktopRect.bottom - m_outputDesktopRect.top;
    if (w <= 0 || h <= 0) return false;

    if (!ensureCachedTexture(device, (UINT)w, (UINT)h, DXGI_FORMAT_B8G8R8A8_UNORM)) {
        return false;
    }

    if (!m_gdiMemDC || !m_gdiBitmap || !m_gdiBits || m_gdiW != w || m_gdiH != h) {
        releaseGdiResources();
        HDC screenDC = GetDC(nullptr);
        m_gdiMemDC = CreateCompatibleDC(screenDC);

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h; // top-down BGRA
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        m_gdiBitmap = CreateDIBSection(screenDC, &bmi, DIB_RGB_COLORS, &m_gdiBits, nullptr, 0);
        if (m_gdiBitmap) {
            m_gdiOldObj = SelectObject(m_gdiMemDC, m_gdiBitmap);
            m_gdiW = w;
            m_gdiH = h;
        }
        ReleaseDC(nullptr, screenDC);
    }

    if (!m_gdiMemDC || !m_gdiBits) return false;

    HDC screenDC = GetDC(nullptr);
    BOOL ok = BitBlt(m_gdiMemDC, 0, 0, w, h, screenDC, m_outputDesktopRect.left, m_outputDesktopRect.top, SRCCOPY);
    ReleaseDC(nullptr, screenDC);
    if (!ok) return false;

    ctx->UpdateSubresource(m_cachedDesktopTex.Get(), 0, nullptr, m_gdiBits, (UINT)(w * 4), 0);
    m_hasValidFrame = true;
    return true;
}

void DesktopCapture::copyFromCachedDesktop(ID3D11DeviceContext* ctx, const RECT& screenRect, ID3D11Texture2D* destTex) {
    if (!ctx || !m_cachedDesktopTex || !destTex) return;

    D3D11_TEXTURE2D_DESC srcDesc{};
    D3D11_TEXTURE2D_DESC dstDesc{};
    m_cachedDesktopTex->GetDesc(&srcDesc);
    destTex->GetDesc(&dstDesc);

    int relLeft = screenRect.left - m_outputDesktopRect.left;
    int relTop  = screenRect.top  - m_outputDesktopRect.top;
    int reqW    = std::min<int>(screenRect.right - screenRect.left, (int)dstDesc.Width);
    int reqH    = std::min<int>(screenRect.bottom - screenRect.top, (int)dstDesc.Height);

    int srcLeft   = std::clamp(relLeft, 0, (int)srcDesc.Width);
    int srcTop    = std::clamp(relTop,  0, (int)srcDesc.Height);
    int srcRight  = std::clamp(relLeft + reqW, 0, (int)srcDesc.Width);
    int srcBottom = std::clamp(relTop  + reqH, 0, (int)srcDesc.Height);

    if (srcRight > srcLeft && srcBottom > srcTop) {
        UINT dstX = (UINT)(srcLeft - relLeft);
        UINT dstY = (UINT)(srcTop  - relTop);

        D3D11_BOX srcBox{};
        srcBox.left   = (UINT)srcLeft;
        srcBox.top    = (UINT)srcTop;
        srcBox.front  = 0;
        srcBox.right  = (UINT)srcRight;
        srcBox.bottom = (UINT)srcBottom;
        srcBox.back   = 1;

        ctx->CopySubresourceRegion(destTex, 0, dstX, dstY, 0, m_cachedDesktopTex.Get(), 0, &srcBox);
    }
}

bool DesktopCapture::captureRegion(
    ID3D11Device* device,
    ID3D11DeviceContext* ctx,
    HMONITOR monitor,
    const RECT& screenRect,
    ID3D11Texture2D* destTex,
    UINT timeoutMs,
    bool forceRecrop,
    bool& outUpdated
) {
    outUpdated = false;
    if (!device || !ctx) {
        return false;
    }

    if (!m_duplication || (monitor != nullptr && m_monitor != monitor)) {
        ULONGLONG now = GetTickCount64();
        if (m_duplication || m_lastRetryTick == 0 || (now - m_lastRetryTick) >= 500) {
            initForMonitor(device, monitor);
        }
    }

    if (!m_duplication) {
        // Fallback path (identical to DesktopWarp): GDI capture on trigger or initial frame,
        // then reuse cached VRAM texture at 0% CPU cost during animation frames!
        if (timeoutMs > 0 || !m_hasValidFrame) {
            if (captureViaGDI(device, ctx, monitor)) {
                if (destTex) copyFromCachedDesktop(ctx, screenRect, destTex);
                outUpdated = true;
            }
        } else if (forceRecrop && destTex && m_cachedDesktopTex) {
            copyFromCachedDesktop(ctx, screenRect, destTex);
            outUpdated = true;
        }
        return m_hasValidFrame;
    }

    DXGI_OUTDUPL_FRAME_INFO frameInfo{};
    ComPtr<IDXGIResource> desktopRes;
    HRESULT hr = m_duplication->AcquireNextFrame(timeoutMs, &frameInfo, &desktopRes);

    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        if (!m_hasValidFrame && timeoutMs > 0) {
            // Prime via GDI once if DXGI had no immediate dirty frame on wake
            if (captureViaGDI(device, ctx, monitor)) {
                if (destTex) copyFromCachedDesktop(ctx, screenRect, destTex);
                outUpdated = true;
            }
        } else if (forceRecrop && m_hasValidFrame && destTex && m_cachedDesktopTex) {
            copyFromCachedDesktop(ctx, screenRect, destTex);
            outUpdated = true;
        }
        return m_hasValidFrame;
    }

    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
        m_duplication.Reset();
        m_lastRetryTick = GetTickCount64();
        if (timeoutMs > 0 && captureViaGDI(device, ctx, monitor)) {
            if (destTex) copyFromCachedDesktop(ctx, screenRect, destTex);
            outUpdated = true;
        }
        return m_hasValidFrame;
    }

    if (FAILED(hr) || !desktopRes) {
        return m_hasValidFrame;
    }

    ComPtr<ID3D11Texture2D> desktopTex;
    if (SUCCEEDED(desktopRes.As(&desktopTex))) {
        D3D11_TEXTURE2D_DESC srcDesc{};
        desktopTex->GetDesc(&srcDesc);

        if (ensureCachedTexture(device, srcDesc.Width, srcDesc.Height, srcDesc.Format)) {
            ctx->CopyResource(m_cachedDesktopTex.Get(), desktopTex.Get());
            if (destTex) {
                copyFromCachedDesktop(ctx, screenRect, destTex);
            }
            m_hasValidFrame = true;
            outUpdated = true;
        }
    }

    m_duplication->ReleaseFrame();
    return m_hasValidFrame;
}
