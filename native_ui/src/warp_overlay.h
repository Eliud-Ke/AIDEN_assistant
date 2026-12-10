#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <wrl/client.h>

class WarpOverlay {
public:
    // Exact locked-in tuned defaults from c:\My Projects\Direct3d\HANDOFF.md
    static constexpr float kStretchDuration = 0.62f;
    static constexpr float kReleaseDuration = 1.85f;
    static constexpr float kPeakPullDepth   = 0.58f;
    static constexpr float kMasterSpeed     = 0.98f;
    static constexpr float kStretchSpeed    = 1.60f;
    static constexpr float kReleaseSpeed    = 1.58f;
    static constexpr float kPullStrength    = 1.60f;
    static constexpr float kWaveCount       = 1.00f;

    WarpOverlay() = default;
    ~WarpOverlay() { shutdown(); }

    bool init(ID3D11Device* device, ID3D11DeviceContext* ctx, IDCompositionDevice* dcompDevice);
    void shutdown();

    // Starts the fullscreen inward pull -> elastic snap-back shockwave on `monitorRect`,
    // placed right behind `pillHwnd` in topmost Z-order.
    bool trigger(const RECT& monitorRect, HWND pillHwnd);

    // Starts the localized sleep collapse dip at normalized monitor UV `(originU, originV)`
    // that snaps back and releases concentric glass waves as the pill disappears.
    bool triggerSleepDip(const RECT& monitorRect, HWND pillHwnd, float originU, float originV);

    // Immediately stops and hides the fullscreen overlay (0% GPU/CPU)
    void cancel();

    // Advances animation by `dt`, renders one fullscreen triangle draw call using `desktopSRV`,
    // and sets `outJustStartedRelease = true` on the exact frame inward pull transitions to shockwave burst.
    void tickAndRender(float dt, ID3D11ShaderResourceView* desktopSRV, bool& outJustStartedRelease, bool waitVSync = false);

    bool isActive() const { return m_state != State::Idle; }
    bool isStretching() const { return m_state == State::Stretching; }
    bool isSleepEffect() const { return m_state == State::SleepDip || m_state == State::SleepWave; }

private:
    enum class State {
        Idle,
        Stretching,
        Releasing,
        SleepDip,
        SleepWave
    };

    struct WarpParamsCB {
        float aspect;
        float pullDepth;
        float edgeWave;
        float rippleRadius;

        float rippleAmp;
        float rippleWidth;
        float rippleFreq;
        float overallEnv;

        float originU;
        float originV;
        float pad0;
        float pad1;
    };
    static_assert(sizeof(WarpParamsCB) == 48, "WarpParamsCB must be 48 bytes");

    bool createOverlayWindow();
    bool ensureSwapChain(int width, int height);
    void hideWindow();

    ID3D11Device* m_device = nullptr;
    ID3D11DeviceContext* m_ctx = nullptr;
    IDCompositionDevice* m_dcompDevice = nullptr;

    HWND m_hwnd = nullptr;
    bool m_visible = false;
    int m_width = 0;
    int m_height = 0;

    Microsoft::WRL::ComPtr<IDXGISwapChain1> m_swapChain;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_rtv;
    Microsoft::WRL::ComPtr<IDCompositionTarget> m_dcompTarget;
    Microsoft::WRL::ComPtr<IDCompositionVisual> m_dcompVisual;

    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_ps;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_psSleepDip;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_cbuffer;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_sampler;

    State m_state = State::Idle;
    float m_stateTime = 0.0f;
    float m_releasePull = 0.0f;
    WarpParamsCB m_params{};
};
