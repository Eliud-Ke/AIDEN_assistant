#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

class DesktopCapture {
public:
    DesktopCapture() = default;
    ~DesktopCapture() { release(); }

    // Initializes DXGI Output Duplication for the output matching `monitor`
    bool initForMonitor(ID3D11Device* device, HMONITOR monitor);

    // Releases DXGI Output Duplication, cached GPU texture, and GDI fallback resources
    void release();

    // Captures latest desktop frame (DXGI Desktop Duplication with automatic GDI BitBlt fallback)
    // and GPU-copies `screenRect` into `destTex`.
    bool captureRegion(
        ID3D11Device* device,
        ID3D11DeviceContext* ctx,
        HMONITOR monitor,
        const RECT& screenRect,
        ID3D11Texture2D* destTex,
        UINT timeoutMs,
        bool forceRecrop,
        bool& outUpdated
    );

    bool hasValidFrame() const { return m_hasValidFrame; }
    HMONITOR currentMonitor() const { return m_monitor; }
    ID3D11ShaderResourceView* cachedDesktopSRV() const { return m_cachedDesktopSRV.Get(); }
    RECT outputDesktopRect() const { return m_outputDesktopRect; }

private:
    bool ensureCachedTexture(ID3D11Device* device, UINT width, UINT height, DXGI_FORMAT fmt);
    bool captureViaGDI(ID3D11Device* device, ID3D11DeviceContext* ctx, HMONITOR monitor);
    void releaseGdiResources();
    void copyFromCachedDesktop(ID3D11DeviceContext* ctx, const RECT& screenRect, ID3D11Texture2D* destTex);

    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> m_duplication;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_cachedDesktopTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_cachedDesktopSRV;
    D3D11_TEXTURE2D_DESC m_cachedDesc{};
    RECT m_outputDesktopRect{};
    HMONITOR m_monitor = nullptr;
    bool m_hasValidFrame = false;
    ULONGLONG m_lastRetryTick = 0;

    // Reusable GDI DIB fallback resources (matching DesktopWarp)
    HDC m_gdiMemDC = nullptr;
    HBITMAP m_gdiBitmap = nullptr;
    HGDIOBJ m_gdiOldObj = nullptr;
    void* m_gdiBits = nullptr;
    int m_gdiW = 0;
    int m_gdiH = 0;
};
