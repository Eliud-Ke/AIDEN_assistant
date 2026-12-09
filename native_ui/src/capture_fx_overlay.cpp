#include "capture_fx_overlay.h"
#include "capture_fx_shaders.h"

#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace {

constexpr const wchar_t* kCaptureFxWindowClass = L"AidenCaptureFxOverlayClass";

float smoothStepFx(float edge0, float edge1, float x) {
    float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

LRESULT CALLBACK CaptureFxWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

bool CaptureFxOverlay::init(ID3D11Device* device, ID3D11DeviceContext* ctx, IDCompositionDevice* dcompDevice) {
    if (!device || !ctx || !dcompDevice) return false;
    m_device = device;
    m_ctx = ctx;
    m_dcompDevice = dcompDevice;

    if (!createOverlayWindow()) return false;

    ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;
    HRESULT hr = D3DCompile(
        kCaptureFxShadersHLSL, std::strlen(kCaptureFxShadersHLSL), "capture_fx_shaders.hlsl",
        nullptr, nullptr, "VSMain", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vsBlob, &errBlob
    );
    if (FAILED(hr) || !vsBlob) return false;

    errBlob.Reset();
    hr = D3DCompile(
        kCaptureFxShadersHLSL, std::strlen(kCaptureFxShadersHLSL), "capture_fx_shaders.hlsl",
        nullptr, nullptr, "PSMain", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &psBlob, &errBlob
    );
    if (FAILED(hr) || !psBlob) return false;

    if (FAILED(m_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs))) return false;
    if (FAILED(m_device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps))) return false;

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(CaptureFxCB);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(m_device->CreateBuffer(&cbDesc, nullptr, &m_cbuffer))) return false;

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(m_device->CreateSamplerState(&sampDesc, &m_sampler))) return false;

    if (FAILED(m_dcompDevice->CreateTargetForHwnd(m_hwnd, TRUE, &m_dcompTarget))) return false;
    if (FAILED(m_dcompDevice->CreateVisual(&m_dcompVisual))) return false;
    if (FAILED(m_dcompTarget->SetRoot(m_dcompVisual.Get()))) return false;

    return true;
}

void CaptureFxOverlay::shutdown() {
    cancel();
    m_dcompVisual.Reset();
    m_dcompTarget.Reset();
    m_rtv.Reset();
    m_swapChain.Reset();
    m_sampler.Reset();
    m_cbuffer.Reset();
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

bool CaptureFxOverlay::createOverlayWindow() {
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = CaptureFxWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = kCaptureFxWindowClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
        kCaptureFxWindowClass,
        L"AIDEN Screenshot FX",
        WS_POPUP,
        0, 0, 100, 100,
        nullptr, nullptr, hInst, nullptr
    );
    if (!m_hwnd) return false;

    // Invisible to screenshots & screen capture — can play right during look_at_screen!
    SetWindowDisplayAffinity(m_hwnd, WDA_EXCLUDEFROMCAPTURE);
    return true;
}

bool CaptureFxOverlay::ensureSwapChain(int width, int height) {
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

bool CaptureFxOverlay::trigger(const RECT& monitorRect, HWND insertAfterHwnd) {
    int w = monitorRect.right - monitorRect.left;
    int h = monitorRect.bottom - monitorRect.top;
    if (!m_hwnd || !ensureSwapChain(w, h)) return false;

    m_active = true;
    m_phase = Phase::PullIn;
    m_elapsed = 0.0f;

    // Clear first frame to transparent before revealing
    if (m_rtv && m_swapChain) {
        float clearCol[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        m_ctx->ClearRenderTargetView(m_rtv.Get(), clearCol);
        m_swapChain->Present(0, 0);
    }

    HWND insertAfter = (insertAfterHwnd && IsWindow(insertAfterHwnd)) ? insertAfterHwnd : HWND_TOPMOST;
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

void CaptureFxOverlay::hideWindow() {
    if (m_visible && m_hwnd) {
        ShowWindow(m_hwnd, SW_HIDE);
        m_visible = false;
    }
}

void CaptureFxOverlay::cancel() {
    m_active = false;
    m_phase = Phase::Idle;
    m_elapsed = 0.0f;
    hideWindow();
}

void CaptureFxOverlay::tickAndRender(float dt, ID3D11ShaderResourceView* desktopSRV, bool waitVSync) {
    if (!m_active) return;

    m_elapsed += dt;

    float pullDepth = 0.0f;
    float centerWave = 1.0f;
    float overallEnv = 1.0f;

    if (m_phase == Phase::PullIn) {
        // Phase 1: Pull desktop glass INWARDS from center outward
        float u = std::clamp(m_elapsed / kPullInDuration, 0.0f, 1.0f);
        float easePull = 1.0f - std::pow(1.0f - u, 2.2f);
        float easeWave = 1.0f - std::pow(1.0f - u, 2.6f);

        pullDepth  = 0.78f * easePull;
        centerWave = easeWave;
        overallEnv = smoothStepFx(0.0f, 0.12f, u);

        if (m_elapsed >= kPullInDuration) {
            m_phase = Phase::StretchOut;
            m_elapsed = 0.0f;
        }
    } else if (m_phase == Phase::StretchOut) {
        // Phase 2: Swing from inward pinch into an exaggerated OUTWARD convex glass stretch,
        // then elastically rebound back to 1:1 rest
        float u = std::clamp(m_elapsed / kStretchOutDuration, 0.0f, 1.0f);
        float tau = m_elapsed;

        // Swings smoothly from +0.78 (inward) -> -0.96 (strong outward stretch) -> damped settle to 0
        float stretchCurve = std::exp(-3.9f * tau) * std::cos(7.2f * tau + 0.18f);
        // Emphasize the outward negative lobe right after launch
        float outwardBoost = -0.58f * std::exp(-std::pow((tau - 0.19f) / 0.13f, 2.0f));
        pullDepth  = 0.78f * stretchCurve + outwardBoost;
        centerWave = 1.0f;
        overallEnv = 1.0f - smoothStepFx(kStretchOutDuration - 0.28f, kStretchOutDuration, tau);

        if (u >= 1.0f) {
            cancel();
            return;
        }
    }

    if (!m_rtv || !m_swapChain || !desktopSRV) return;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(m_ctx->Map(m_cbuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        auto* cb = static_cast<CaptureFxCB*>(mapped.pData);
        cb->aspect = (m_height > 0) ? ((float)m_width / (float)m_height) : 1.777f;
        cb->pullDepth = pullDepth;
        cb->centerWave = centerWave;
        cb->overallEnv = overallEnv;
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
    m_ctx->PSSetShader(m_ps.Get(), nullptr, 0);

    ID3D11Buffer* cbs[] = { m_cbuffer.Get() };
    ID3D11ShaderResourceView* srvs[] = { desktopSRV };
    ID3D11SamplerState* samps[] = { m_sampler.Get() };
    m_ctx->PSSetConstantBuffers(0, 1, cbs);
    m_ctx->PSSetShaderResources(0, 1, srvs);
    m_ctx->PSSetSamplers(0, 1, samps);

    m_ctx->Draw(3, 0);

    ID3D11ShaderResourceView* nullSRV[] = { nullptr };
    m_ctx->PSSetShaderResources(0, 1, nullSRV);
    ID3D11RenderTargetView* nullRTV[] = { nullptr };
    m_ctx->OMSetRenderTargets(1, nullRTV, nullptr);

    m_swapChain->Present(waitVSync ? 1 : 0, 0);
}
