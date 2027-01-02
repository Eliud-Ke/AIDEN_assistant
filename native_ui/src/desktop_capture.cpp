#include "desktop_capture.h"

#include <algorithm>

using Microsoft::WRL::ComPtr;

namespace {

inline bool rectsIntersect(const RECT& a, const RECT& b) {
    return a.left < b.right && a.right > b.left && a.top < b.bottom && a.bottom > b.top;
}

inline bool rectContainedIn(const RECT& inner, const RECT& outer) {
    return inner.left >= outer.left && inner.right <= outer.right &&
           inner.top >= outer.top && inner.bottom <= outer.bottom;
}

} // namespace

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
    m_monitor = nullptr;
    m_hasValidFrame = false;
    m_outputDesktopRect = {};
    m_metaBuffer.clear();
    m_metaBuffer.shrink_to_fit();
    releaseGdiResources();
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

bool DesktopCapture::captureRegionViaGDI(
    ID3D11DeviceContext* ctx,
    HMONITOR monitor,
    const RECT& canvasScreenRect,
    ID3D11Texture2D* destTex
) {
    if (!ctx || !destTex) return false;

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (monitor && GetMonitorInfoW(monitor, &mi)) {
        m_outputDesktopRect = mi.rcMonitor;
        m_monitor = monitor;
    } else {
        m_outputDesktopRect = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    }

    D3D11_TEXTURE2D_DESC dstDesc{};
    destTex->GetDesc(&dstDesc);

    int reqW = std::min<int>(canvasScreenRect.right - canvasScreenRect.left, (int)dstDesc.Width);
    int reqH = std::min<int>(canvasScreenRect.bottom - canvasScreenRect.top, (int)dstDesc.Height);
    if (reqW <= 0 || reqH <= 0) return false;

    // Region-only DIB sized strictly to the HUD canvas (never full 1080p/4K monitor)
    if (!m_gdiMemDC || !m_gdiBitmap || !m_gdiBits || m_gdiW != reqW || m_gdiH != reqH) {
        releaseGdiResources();
        HDC screenDC = GetDC(nullptr);
        m_gdiMemDC = CreateCompatibleDC(screenDC);

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = reqW;
        bmi.bmiHeader.biHeight = -reqH; // top-down BGRA
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        m_gdiBitmap = CreateDIBSection(screenDC, &bmi, DIB_RGB_COLORS, &m_gdiBits, nullptr, 0);
        if (m_gdiBitmap) {
            m_gdiOldObj = SelectObject(m_gdiMemDC, m_gdiBitmap);
            m_gdiW = reqW;
            m_gdiH = reqH;
        }
        ReleaseDC(nullptr, screenDC);
    }

    if (!m_gdiMemDC || !m_gdiBits) return false;

    HDC screenDC = GetDC(nullptr);
    BOOL ok = BitBlt(m_gdiMemDC, 0, 0, reqW, reqH, screenDC, canvasScreenRect.left, canvasScreenRect.top, SRCCOPY);
    ReleaseDC(nullptr, screenDC);
    if (!ok) return false;

    D3D11_BOX dstBox{};
    dstBox.left = 0;
    dstBox.top = 0;
    dstBox.front = 0;
    dstBox.right = (UINT)reqW;
    dstBox.bottom = (UINT)reqH;
    dstBox.back = 1;

    ctx->UpdateSubresource(destTex, 0, &dstBox, m_gdiBits, (UINT)(reqW * 4), 0);
    m_hasValidFrame = true;
    return true;
}

void DesktopCapture::copySubRectFromDesktop(
    ID3D11DeviceContext* ctx,
    ID3D11Texture2D* srcDesktopTex,
    const RECT& canvasScreenRect,
    const RECT& copyScreenRect,
    ID3D11Texture2D* destTex
) {
    if (!ctx || !srcDesktopTex || !destTex) return;

    D3D11_TEXTURE2D_DESC srcDesc{};
    D3D11_TEXTURE2D_DESC dstDesc{};
    srcDesktopTex->GetDesc(&srcDesc);
    destTex->GetDesc(&dstDesc);

    // Clamp copyScreenRect to canvasScreenRect first
    int copyLeft   = std::max(copyScreenRect.left, canvasScreenRect.left);
    int copyTop    = std::max(copyScreenRect.top, canvasScreenRect.top);
    int copyRight  = std::min(copyScreenRect.right, canvasScreenRect.right);
    int copyBottom = std::min(copyScreenRect.bottom, canvasScreenRect.bottom);
    if (copyRight <= copyLeft || copyBottom <= copyTop) return;

    int relLeft   = copyLeft   - m_outputDesktopRect.left;
    int relTop    = copyTop    - m_outputDesktopRect.top;
    int relRight  = copyRight  - m_outputDesktopRect.left;
    int relBottom = copyBottom - m_outputDesktopRect.top;

    int srcLeft   = std::clamp(relLeft,   0, (int)srcDesc.Width);
    int srcTop    = std::clamp(relTop,    0, (int)srcDesc.Height);
    int srcRight  = std::clamp(relRight,  0, (int)srcDesc.Width);
    int srcBottom = std::clamp(relBottom, 0, (int)srcDesc.Height);

    if (srcRight <= srcLeft || srcBottom <= srcTop) return;

    int dstX = (srcLeft + m_outputDesktopRect.left) - canvasScreenRect.left;
    int dstY = (srcTop  + m_outputDesktopRect.top)  - canvasScreenRect.top;
    if (dstX < 0 || dstY < 0 || dstX >= (int)dstDesc.Width || dstY >= (int)dstDesc.Height) return;

    int copyW = std::min(srcRight - srcLeft, (int)dstDesc.Width - dstX);
    int copyH = std::min(srcBottom - srcTop, (int)dstDesc.Height - dstY);
    if (copyW <= 0 || copyH <= 0) return;

    D3D11_BOX srcBox{};
    srcBox.left   = (UINT)srcLeft;
    srcBox.top    = (UINT)srcTop;
    srcBox.front  = 0;
    srcBox.right  = (UINT)(srcLeft + copyW);
    srcBox.bottom = (UINT)(srcTop + copyH);
    srcBox.back   = 1;

    ctx->CopySubresourceRegion(destTex, 0, (UINT)dstX, (UINT)dstY, 0, srcDesktopTex, 0, &srcBox);
}

void DesktopCapture::analyzeFrameMetadata(
    const DXGI_OUTDUPL_FRAME_INFO& frameInfo,
    const RECT& canvasRelRect,
    const RECT& activeRelRect,
    bool& outHitsActive,
    bool& outHitsOutside
) {
    outHitsActive = false;
    outHitsOutside = false;

    if (!m_duplication || frameInfo.TotalMetadataBufferSize == 0) {
        // Conservative fallback when driver reports frame present without rect metadata
        outHitsActive = true;
        outHitsOutside = true;
        return;
    }

    if (m_metaBuffer.size() < frameInfo.TotalMetadataBufferSize) {
        m_metaBuffer.resize(frameInfo.TotalMetadataBufferSize);
    }

    bool anyMetadataRead = false;

    // 1. Check DXGI move rects (scrolling / dragged windows behind HUD)
    UINT moveBytes = 0;
    HRESULT hrMove = m_duplication->GetFrameMoveRects(
        (UINT)m_metaBuffer.size(),
        reinterpret_cast<DXGI_OUTDUPL_MOVE_RECT*>(m_metaBuffer.data()),
        &moveBytes
    );
    if (SUCCEEDED(hrMove)) {
        anyMetadataRead = true;
        UINT moveCount = moveBytes / sizeof(DXGI_OUTDUPL_MOVE_RECT);
        const auto* moves = reinterpret_cast<const DXGI_OUTDUPL_MOVE_RECT*>(m_metaBuffer.data());
        for (UINT i = 0; i < moveCount; ++i) {
            const RECT& dst = moves[i].DestinationRect;
            if (rectsIntersect(dst, activeRelRect)) {
                outHitsActive = true;
            }
            if (rectsIntersect(dst, canvasRelRect) && !rectContainedIn(dst, activeRelRect)) {
                outHitsOutside = true;
            }
            if (outHitsActive && outHitsOutside) return;
        }
    }

    // 2. Check DXGI dirty rects (video, animations, cursor/text/clock updates)
    UINT dirtyBytes = 0;
    HRESULT hrDirty = m_duplication->GetFrameDirtyRects(
        (UINT)m_metaBuffer.size(),
        reinterpret_cast<RECT*>(m_metaBuffer.data()),
        &dirtyBytes
    );
    if (SUCCEEDED(hrDirty)) {
        anyMetadataRead = true;
        UINT dirtyCount = dirtyBytes / sizeof(RECT);
        const auto* dirties = reinterpret_cast<const RECT*>(m_metaBuffer.data());
        for (UINT i = 0; i < dirtyCount; ++i) {
            const RECT& rc = dirties[i];
            if (rectsIntersect(rc, activeRelRect)) {
                outHitsActive = true;
            }
            if (rectsIntersect(rc, canvasRelRect) && !rectContainedIn(rc, activeRelRect)) {
                outHitsOutside = true;
            }
            if (outHitsActive && outHitsOutside) return;
        }
    }

    if (!anyMetadataRead) {
        outHitsActive = true;
        outHitsOutside = true;
    }
}

bool DesktopCapture::captureRegion(
    ID3D11Device* device,
    ID3D11DeviceContext* ctx,
    HMONITOR monitor,
    const RECT& canvasScreenRect,
    const RECT& activeScreenRect,
    ID3D11Texture2D* destTex,
    UINT timeoutMs,
    bool forceFullCanvas,
    bool& outUpdated,
    bool& outOutsideDirty
) {
    outUpdated = false;
    outOutsideDirty = false;
    if (!device || !ctx || !destTex) {
        return false;
    }

    if (!m_duplication || (monitor != nullptr && m_monitor != monitor)) {
        ULONGLONG now = GetTickCount64();
        if (m_duplication || m_lastRetryTick == 0 || (now - m_lastRetryTick) >= 500) {
            initForMonitor(device, monitor);
        }
    }

    if (!m_duplication) {
        // Region-only GDI fallback (copies HUD canvas rect only, never full monitor)
        if (timeoutMs > 0 || forceFullCanvas || !m_hasValidFrame) {
            if (captureRegionViaGDI(ctx, monitor, canvasScreenRect, destTex)) {
                outUpdated = true;
            }
        }
        return m_hasValidFrame;
    }

    DXGI_OUTDUPL_FRAME_INFO frameInfo{};
    ComPtr<IDXGIResource> desktopRes;
    HRESULT hr = m_duplication->AcquireNextFrame(timeoutMs, &frameInfo, &desktopRes);

    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        if ((!m_hasValidFrame && timeoutMs > 0) || forceFullCanvas) {
            // Prime canvas via fast region-only GDI BitBlt when DXGI has no pending desktop present
            if (captureRegionViaGDI(ctx, monitor, canvasScreenRect, destTex)) {
                outUpdated = true;
            }
        }
        return m_hasValidFrame;
    }

    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
        m_duplication.Reset();
        m_lastRetryTick = GetTickCount64();
        if ((timeoutMs > 0 || forceFullCanvas) && captureRegionViaGDI(ctx, monitor, canvasScreenRect, destTex)) {
            outUpdated = true;
        }
        return m_hasValidFrame;
    }

    if (FAILED(hr) || !desktopRes) {
        return m_hasValidFrame;
    }

    // Pointer-only or unpresented initial DXGI frame (LastPresentTime == 0):
    // Right after DuplicateOutput(), DXGI often returns S_OK with an uninitialized all-black
    // texture before DWM's next present. Never copy that blank surface; fall back to GDI if we need a frame.
    if (frameInfo.LastPresentTime.QuadPart == 0 && frameInfo.AccumulatedFrames == 0) {
        m_duplication->ReleaseFrame();
        if (!m_hasValidFrame || forceFullCanvas) {
            if (captureRegionViaGDI(ctx, monitor, canvasScreenRect, destTex)) {
                outUpdated = true;
            }
        }
        return m_hasValidFrame;
    }

    ComPtr<ID3D11Texture2D> desktopTex;
    if (SUCCEEDED(desktopRes.As(&desktopTex))) {
        if (forceFullCanvas || !m_hasValidFrame) {
            copySubRectFromDesktop(ctx, desktopTex.Get(), canvasScreenRect, canvasScreenRect, destTex);
            m_hasValidFrame = true;
            outUpdated = true;
        } else {
            RECT canvasRelRect = {
                canvasScreenRect.left   - m_outputDesktopRect.left,
                canvasScreenRect.top    - m_outputDesktopRect.top,
                canvasScreenRect.right  - m_outputDesktopRect.left,
                canvasScreenRect.bottom - m_outputDesktopRect.top
            };
            RECT activeRelRect = {
                activeScreenRect.left   - m_outputDesktopRect.left,
                activeScreenRect.top    - m_outputDesktopRect.top,
                activeScreenRect.right  - m_outputDesktopRect.left,
                activeScreenRect.bottom - m_outputDesktopRect.top
            };

            bool hitsActive = false;
            bool hitsOutside = false;
            analyzeFrameMetadata(frameInfo, canvasRelRect, activeRelRect, hitsActive, hitsOutside);
            outOutsideDirty = hitsOutside;

            if (hitsActive) {
                copySubRectFromDesktop(ctx, desktopTex.Get(), canvasScreenRect, activeScreenRect, destTex);
                outUpdated = true;
            }
        }
    }

    m_duplication->ReleaseFrame();
    return m_hasValidFrame;
}
