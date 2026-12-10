#include "warp_overlay.h"
#include "warp_shaders.h"

#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace {

constexpr const wchar_t* kWarpWindowClass = L"AidenDesktopWarpOverlayClass";

float smoothStep(float edge0, float edge1, float x) {
    float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

LRESULT CALLBACK WarpWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

bool WarpOverlay::init(ID3D11Device* device, ID3D11DeviceContext* ctx, IDCompositionDevice* dcompDevice) {
    if (!device || !ctx || !dcompDevice) return false;
    m_device = device;
    m_ctx = ctx;
    m_dcompDevice = dcompDevice;

    if (!createOverlayWindow()) return false;

    // Compile embedded DesktopWarp HLSL shaders
    ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;
    HRESULT hr = D3DCompile(
        kWarpShadersHLSL, std::strlen(kWarpShadersHLSL), "warp_shaders.hlsl",
        nullptr, nullptr, "VSMain", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vsBlob, &errBlob
    );
    if (FAILED(hr) || !vsBlob) return false;

    errBlob.Reset();
    hr = D3DCompile(
        kWarpShadersHLSL, std::strlen(kWarpShadersHLSL), "warp_shaders.hlsl",
        nullptr, nullptr, "PSMain", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &psBlob, &errBlob
    );
    if (FAILED(hr) || !psBlob) return false;

    ComPtr<ID3DBlob> psSleepBlob;
    errBlob.Reset();
    hr = D3DCompile(
        kWarpShadersHLSL, std::strlen(kWarpShadersHLSL), "warp_shaders.hlsl",
        nullptr, nullptr, "PS_SleepDip", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &psSleepBlob, &errBlob
    );
    if (FAILED(hr) || !psSleepBlob) return false;

    if (FAILED(m_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs))) return false;
    if (FAILED(m_device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps))) return false;
    if (FAILED(m_device->CreatePixelShader(psSleepBlob->GetBufferPointer(), psSleepBlob->GetBufferSize(), nullptr, &m_psSleepDip))) return false;

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(WarpParamsCB);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(m_device->CreateBuffer(&cbDesc, nullptr, &m_cbuffer))) return false;

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_MIRROR;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_MIRROR;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_MIRROR;
    sampDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(m_device->CreateSamplerState(&sampDesc, &m_sampler))) return false;

    if (FAILED(m_dcompDevice->CreateTargetForHwnd(m_hwnd, TRUE, &m_dcompTarget))) return false;
    if (FAILED(m_dcompDevice->CreateVisual(&m_dcompVisual))) return false;
    if (FAILED(m_dcompTarget->SetRoot(m_dcompVisual.Get()))) return false;

    return true;
}

void WarpOverlay::shutdown() {
    cancel();
    m_dcompVisual.Reset();
    m_dcompTarget.Reset();
    m_rtv.Reset();
    m_swapChain.Reset();
    m_sampler.Reset();
    m_cbuffer.Reset();
    m_psSleepDip.Reset();
    m_ps.Reset();
    m_vs.Reset();
    if (m_hwnd) {
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
    m_device = nullptr;
    m_ctx = nullptr;
    m_dcompDevice = nullptr;
    m_width = 0;
    m_height = 0;
}

bool WarpOverlay::createOverlayWindow() {
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WarpWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = kWarpWindowClass;
    RegisterClassExW(&wc); // Ok if already registered

    m_hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
        kWarpWindowClass,
        L"AIDEN Desktop Warp",
        WS_POPUP,
        0, 0, 100, 100,
        nullptr, nullptr, hInst, nullptr
    );
    if (!m_hwnd) return false;

    // Exclude fullscreen warp overlay from capture (zero self-feedback)
    SetWindowDisplayAffinity(m_hwnd, WDA_EXCLUDEFROMCAPTURE);
    return true;
}

bool WarpOverlay::ensureSwapChain(int width, int height) {
    if (width <= 0 || height <= 0 || !m_device || !m_dcompVisual) return false;
    if (m_swapChain && m_width == width && m_height == height) {
        return true;
    }

    m_rtv.Reset();
    m_swapChain.Reset();

    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(m_device->QueryInterface(IID_PPV_ARGS(&dxgiDevice)))) return false;
    if (FAILED(dxgiDevice->GetAdapter(&adapter))) return false;
    if (FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = (UINT)width;
    desc.Height = (UINT)height;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Stereo = FALSE;
    desc.SampleDesc = { 1, 0 };
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    if (FAILED(factory->CreateSwapChainForComposition(m_device, &desc, nullptr, &m_swapChain))) {
        return false;
    }

    ComPtr<ID3D11Texture2D> backbuffer;
    if (FAILED(m_swapChain->GetBuffer(0, IID_PPV_ARGS(&backbuffer)))) return false;
    if (FAILED(m_device->CreateRenderTargetView(backbuffer.Get(), nullptr, &m_rtv))) return false;

    m_dcompVisual->SetContent(m_swapChain.Get());
    m_dcompDevice->Commit();

    m_width = width;
    m_height = height;
    return true;
}

bool WarpOverlay::trigger(const RECT& monitorRect, HWND pillHwnd) {
    int w = monitorRect.right - monitorRect.left;
    int h = monitorRect.bottom - monitorRect.top;
    if (!m_hwnd || !ensureSwapChain(w, h)) return false;

    m_state = State::Stretching;
    m_stateTime = 0.0f;
    m_releasePull = 0.0f;
    m_params = {};
    m_params.aspect = (float)w / (float)h;
    m_params.rippleWidth = 0.08f;
    m_params.rippleFreq = 26.0f;
    m_params.originU = 0.5f;
    m_params.originV = 0.5f;

    // Position fullscreen warp overlay on the active monitor directly BEHIND the pill HWND
    HWND insertAfter = (pillHwnd && IsWindow(pillHwnd)) ? pillHwnd : HWND_TOPMOST;
    SetWindowPos(
        m_hwnd,
        insertAfter,
        monitorRect.left,
        monitorRect.top,
        w,
        h,
        SWP_NOACTIVATE | SWP_SHOWWINDOW
    );
    m_visible = true;
    return true;
}

bool WarpOverlay::triggerSleepDip(const RECT& monitorRect, HWND pillHwnd, float originU, float originV) {
    int w = monitorRect.right - monitorRect.left;
    int h = monitorRect.bottom - monitorRect.top;
    if (!m_hwnd || !ensureSwapChain(w, h)) return false;

    m_state = State::SleepDip;
    m_stateTime = 0.0f;
    m_releasePull = 0.0f;
    m_params = {};
    m_params.aspect = (h > 0) ? ((float)w / (float)h) : 1.777f;
    m_params.originU = std::clamp(originU, 0.05f, 0.95f);
    m_params.originV = std::clamp(originV, 0.05f, 0.95f);
    m_params.rippleWidth = 0.085f;
    m_params.rippleFreq = 22.0f;

    HWND insertAfter = (pillHwnd && IsWindow(pillHwnd)) ? pillHwnd : HWND_TOPMOST;
    SetWindowPos(
        m_hwnd,
        insertAfter,
        monitorRect.left,
        monitorRect.top,
        w,
        h,
        SWP_NOACTIVATE | SWP_SHOWWINDOW
    );
    m_visible = true;
    return true;
}

void WarpOverlay::hideWindow() {
    if (m_visible && m_hwnd) {
        ShowWindow(m_hwnd, SW_HIDE);
        m_visible = false;
    }
}

void WarpOverlay::cancel() {
    m_state = State::Idle;
    m_stateTime = 0.0f;
    hideWindow();
}

void WarpOverlay::tickAndRender(float dt, ID3D11ShaderResourceView* desktopSRV, bool& outJustStartedRelease, bool waitVSync) {
    outJustStartedRelease = false;
    if (m_state == State::Idle) return;

    m_params.aspect = (m_height > 0) ? ((float)m_width / (float)m_height) : 1.777f;
    const float scaledPull = kPeakPullDepth * kPullStrength;
    constexpr float kSleepDipDuration  = 0.19f;
    constexpr float kSleepWaveDuration = 0.72f;
    constexpr float kSleepDipPeak      = 0.13f;

    if (m_state == State::Stretching) {
        m_stateTime += dt * kMasterSpeed * kStretchSpeed;
        float u = std::clamp(m_stateTime / kStretchDuration, 0.0f, 1.0f);

        float easePull = 1.0f - std::pow(1.0f - u, 2.3f);
        float easeWave = 1.0f - std::pow(1.0f - u, 2.8f);

        m_params.pullDepth    = scaledPull * easePull;
        m_params.edgeWave     = easeWave;
        m_params.rippleAmp    = 0.0f;
        m_params.rippleRadius = 0.0f;
        m_params.rippleWidth  = 0.08f;
        m_params.rippleFreq   = 26.0f;
        m_params.overallEnv   = smoothStep(0.0f, 0.08f, u);

        if (m_stateTime >= kStretchDuration) {
            m_releasePull = m_params.pullDepth;
            m_state = State::Releasing;
            m_stateTime = 0.0f;
            outJustStartedRelease = true;
        }
    } else if (m_state == State::Releasing) {
        m_stateTime += dt * kMasterSpeed * kReleaseSpeed;
        float tau = m_stateTime;

        // 1. Damped elastic snap-back outward
        float recoil = std::exp(-4.6f * tau) * std::cos(11.4f * tau);
        m_params.pullDepth = m_releasePull * recoil;
        m_params.edgeWave  = 1.0f;

        // 2. Outward-traveling refracting glass shockwave ripple from center -> edges
        float rippleRamp  = smoothStep(0.0f, 0.08f, tau);
        float rippleDecay = std::exp(-2.00f * tau);
        float ripScale    = 0.5f + 0.5f * kPullStrength;

        if (kWaveCount >= 0.05f) {
            float freq = 8.5f * kWaveCount;
            float baseAmp = 0.98f / std::max(freq, 6.0f);
            m_params.rippleAmp    = baseAmp * ripScale * rippleRamp * rippleDecay;
            m_params.rippleRadius = 0.08f + 0.86f * tau;
            m_params.rippleWidth  = (0.068f + 0.065f * tau) * (0.85f + 0.06f * kWaveCount);
            m_params.rippleFreq   = freq;
        } else {
            m_params.rippleAmp = 0.0f;
        }

        // Seamless fade-out before hiding fullscreen overlay
        m_params.overallEnv = 1.0f - smoothStep(kReleaseDuration - 0.30f, kReleaseDuration, tau);

        if (tau >= kReleaseDuration) {
            m_state = State::Idle;
            hideWindow();
            return;
        }
    } else if (m_state == State::SleepDip) {
        m_stateTime += dt;
        float u = std::clamp(m_stateTime / kSleepDipDuration, 0.0f, 1.0f);
        // Smooth inward sink that deepens right as the shrinking pill collapses to its vanishing sphere
        float dipCurve = u * u * (2.0f - u);
        m_params.pullDepth    = kSleepDipPeak * dipCurve;
        m_params.rippleAmp    = 0.0f;
        m_params.rippleRadius = 0.0f;
        m_params.overallEnv   = smoothStep(0.0f, 0.25f, u);

        if (m_stateTime >= kSleepDipDuration) {
            m_releasePull = m_params.pullDepth;
            m_state = State::SleepWave;
            m_stateTime = 0.0f;
        }
    } else if (m_state == State::SleepWave) {
        m_stateTime += dt;
        float tau = m_stateTime;

        // 1. Gentle elastic snap-back of the localized dip
        float recoil = std::exp(-8.2f * tau) * std::cos(16.5f * tau);
        m_params.pullDepth = m_releasePull * recoil;

        // 2. Subtle local refractive ripples that dissipate well before screen edges
        float rippleRamp  = smoothStep(0.0f, 0.050f, tau);
        float rippleDecay = std::exp(-3.80f * tau);
        m_params.rippleAmp    = 0.022f * rippleRamp * rippleDecay;
        m_params.rippleRadius = 0.015f + 0.36f * tau;
        m_params.rippleWidth  = 0.045f + 0.032f * tau;
        m_params.rippleFreq   = 26.0f;

        m_params.overallEnv = 1.0f - smoothStep(kSleepWaveDuration - 0.22f, kSleepWaveDuration, tau);

        if (tau >= kSleepWaveDuration) {
            m_state = State::Idle;
            hideWindow();
            return;
        }
    }

    if (!desktopSRV || !m_rtv || !m_swapChain) return;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(m_ctx->Map(m_cbuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        std::memcpy(mapped.pData, &m_params, sizeof(WarpParamsCB));
        m_ctx->Unmap(m_cbuffer.Get(), 0);
    }

    D3D11_VIEWPORT vp{};
    vp.Width = (float)m_width;
    vp.Height = (float)m_height;
    vp.MaxDepth = 1.0f;

    ID3D11RenderTargetView* rtv = m_rtv.Get();
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    m_ctx->RSSetViewports(1, &vp);
    m_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);

    m_ctx->IASetInputLayout(nullptr);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_ctx->VSSetShader(m_vs.Get(), nullptr, 0);
    m_ctx->PSSetShader(isSleepEffect() ? m_psSleepDip.Get() : m_ps.Get(), nullptr, 0);

    ID3D11Buffer* cbs[] = { m_cbuffer.Get() };
    ID3D11ShaderResourceView* srvs[] = { desktopSRV };
    ID3D11SamplerState* samps[] = { m_sampler.Get() };
    m_ctx->PSSetConstantBuffers(0, 1, cbs);
    m_ctx->PSSetShaderResources(0, 1, srvs);
    m_ctx->PSSetSamplers(0, 1, samps);

    // Single fullscreen triangle draw call
    m_ctx->Draw(3, 0);

    ID3D11ShaderResourceView* nullSRV[] = { nullptr };
    m_ctx->PSSetShaderResources(0, 1, nullSRV);
    ID3D11RenderTargetView* nullRTV[] = { nullptr };
    m_ctx->OMSetRenderTargets(1, nullRTV, nullptr);

    // Pace VSync here only when no PillRenderer swapchain is presenting on top of us
    m_swapChain->Present(waitVSync ? 1 : 0, 0);
}
