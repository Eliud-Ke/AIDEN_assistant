#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <wrl/client.h>

class CaptureFxOverlay {
public:
    static constexpr float kPullInDuration    = 0.34f;
    static constexpr float kStretchOutDuration = 1.05f;

    CaptureFxOverlay() = default;
    ~CaptureFxOverlay() { shutdown(); }

    bool init(ID3D11Device* device, ID3D11DeviceContext* ctx, IDCompositionDevice* dcompDevice);
    void shutdown();

    // Triggers the bright top-right -> bottom-left wave arch animation on `monitorRect`
    bool trigger(const RECT& monitorRect, HWND insertAfterHwnd = HWND_TOPMOST);

    // Cancels and hides the overlay immediately (0% GPU/CPU)
    void cancel();

    // Advances and renders one frame using `desktopSRV` for glass refraction; hides automatically on completion
    void tickAndRender(float dt, ID3D11ShaderResourceView* desktopSRV, bool waitVSync = false);

    bool isActive() const { return m_active; }

private:
    struct CaptureFxCB {
        float aspect;
        float pullDepth;
        float centerWave;
        float overallEnv;
    };
    static_assert(sizeof(CaptureFxCB) == 16, "CaptureFxCB must be 16 bytes");

    enum class Phase {
        Idle,
        PullIn,
        StretchOut
    };

    bool createOverlayWindow();
    bool ensureSwapChain(int width, int height);
    void hideWindow();

    ID3D11Device* m_device = nullptr;
    ID3D11DeviceContext* m_ctx = nullptr;
    IDCompositionDevice* m_dcompDevice = nullptr;

    HWND m_hwnd = nullptr;
    bool m_visible = false;
    bool m_active = false;
    Phase m_phase = Phase::Idle;
    int m_width = 0;
    int m_height = 0;
    float m_elapsed = 0.0f;

    Microsoft::WRL::ComPtr<IDXGISwapChain1> m_swapChain;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_rtv;
    Microsoft::WRL::ComPtr<IDCompositionTarget> m_dcompTarget;
    Microsoft::WRL::ComPtr<IDCompositionVisual> m_dcompVisual;

    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_ps;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_cbuffer;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_sampler;
};
