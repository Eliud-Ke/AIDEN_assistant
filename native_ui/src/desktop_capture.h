#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdint>
#include <vector>

class DesktopCapture {
public:
    DesktopCapture() = default;
    ~DesktopCapture() { release(); }

    // Initializes DXGI Output Duplication for the output matching `monitor`
    bool initForMonitor(ID3D11Device* device, HMONITOR monitor);

    // Releases DXGI Output Duplication and GDI fallback resources
    void release();

    // Captures latest desktop frame via DXGI Desktop Duplication (with region-only GDI fallback)
    // and directly GPU-copies ONLY the active sub-region (or full canvas when forced) into `destTex`.
    // Uses DXGI dirty/move rect metadata to skip copies completely when changes are outside the HUD.
    bool captureRegion(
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
    );

    // Immediate region-only GDI desktop snapshot (guaranteed real pixels on frame 0,
    // zero DXGI warm-up black frame, ideal for pre-show capture in Recording Mode).
    bool captureRegionViaGDI(
        ID3D11DeviceContext* ctx,
        HMONITOR monitor,
        const RECT& canvasScreenRect,
        ID3D11Texture2D* destTex
    );

    bool hasValidFrame() const { return m_hasValidFrame; }
    HMONITOR currentMonitor() const { return m_monitor; }

private:
    void releaseGdiResources();
    void copySubRectFromDesktop(
        ID3D11DeviceContext* ctx,
        ID3D11Texture2D* srcDesktopTex,
        const RECT& canvasScreenRect,
        const RECT& copyScreenRect,
        ID3D11Texture2D* destTex
    );
    void analyzeFrameMetadata(
        const DXGI_OUTDUPL_FRAME_INFO& frameInfo,
        const RECT& canvasRelRect,
        const RECT& activeRelRect,
        bool& outHitsActive,
        bool& outHitsOutside
    );

    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> m_duplication;
    RECT m_outputDesktopRect{};
    HMONITOR m_monitor = nullptr;
    bool m_hasValidFrame = false;
    ULONGLONG m_lastRetryTick = 0;
    std::vector<uint8_t> m_metaBuffer;

    // Reusable region-sized GDI DIB fallback resources (sized to HUD canvas only, never full monitor)
    HDC m_gdiMemDC = nullptr;
    HBITMAP m_gdiBitmap = nullptr;
    HGDIOBJ m_gdiOldObj = nullptr;
    void* m_gdiBits = nullptr;
    int m_gdiW = 0;
    int m_gdiH = 0;
};
