#include "pill_renderer.h"
#include "glass_shaders.h"

#include <d3dcompiler.h>
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <algorithm>
#include <cmath>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace {

struct BlurCB {
    float texelSize[2];
    float offset;
    float pad;
};

struct GlassCB {
    float canvasSize[2];
    float pillCenter[2];
    float pillHalfSize[2];
    float cornerRadius;
    float opacity;
    float time;
    float thinking;
    float hasBackdrop;
    float dpiScale;
};

constexpr float kInputPillW = 492.0f;
constexpr float kInputPillH = 60.0f;
constexpr float kInputCornerR = 30.0f;

constexpr float kThinkingPillH = 52.0f;
constexpr float kThinkingCornerR = 26.0f;

constexpr float kResponsePillW = 548.0f;
constexpr float kResponseCornerR = 26.0f;
constexpr float kResponseTopPad = 20.0f;
constexpr float kResponseBottomPad = 14.0f;
constexpr float kResponseSidePad = 24.0f;
constexpr float kResponseMaxViewportH = 410.0f;
constexpr float kResponseMinViewportH = 42.0f;
constexpr float kFollowupBarH = 56.0f;

float getDpiScaleForMonitor(HMONITOR monitor) {
    UINT dpiX = 96, dpiY = 96;
    if (monitor && SUCCEEDED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY))) {
        return std::max(1.0f, (float)dpiX / 96.0f);
    }
    return 1.0f;
}

bool createBlurTarget(ID3D11Device* dev, UINT w, UINT h, ComPtr<ID3D11Texture2D>& tex,
                      ComPtr<ID3D11RenderTargetView>& rtv, ComPtr<ID3D11ShaderResourceView>& srv) {
    w = std::max(1u, w);
    h = std::max(1u, h);

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    if (FAILED(dev->CreateTexture2D(&desc, nullptr, &tex))) return false;
    if (FAILED(dev->CreateRenderTargetView(tex.Get(), nullptr, &rtv))) return false;
    if (FAILED(dev->CreateShaderResourceView(tex.Get(), nullptr, &srv))) return false;
    return true;
}

std::wstring formatStatusLabel(const std::wstring& raw) {
    std::wstring s = raw;
    while (!s.empty() && (s.back() == L'.' || s.back() == L' ')) s.pop_back();
    if (s.empty()) s = L"Thinking";
    return s;
}

} // namespace

bool PillRenderer::init(HWND hwnd) {
    m_hwnd = hwnd;
    QueryPerformanceFrequency(&m_qpcFreq);
    QueryPerformanceCounter(&m_lastFrameQpc);

    // Exclude our own glass overlay from Desktop Duplication so it never refracts itself
    SetWindowDisplayAffinity(m_hwnd, WDA_EXCLUDEFROMCAPTURE);

    if (!createDeviceAndShaders()) return false;
    if (!createTextFormats()) return false;

    POINT pt{};
    GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    updateMonitorGeometry(mon);

    if (!createSwapChainAndTargets(m_canvasPhysW, m_canvasPhysH)) return false;

    m_warpOverlay.init(m_d3dDevice.Get(), m_d3dContext.Get(), m_dcompDevice.Get());
    m_captureFx.init(m_d3dDevice.Get(), m_d3dContext.Get(), m_dcompDevice.Get());
    m_icons.init(m_d2dContext.Get());

    m_pillW.snap(kInputPillW);
    m_pillH.snap(kInputPillH);
    m_cornerR.snap(kInputCornerR);
    m_opacity.snap(0.0f);
    m_thinkingBlend.snap(0.0f);
    m_responseFade.snap(0.0f);

    rebuildInputLayout();
    rebuildThinkingLayout();
    return true;
}

void PillRenderer::shutdown() {
    m_captureFx.shutdown();
    m_warpOverlay.shutdown();
    m_capture.release();
    m_icons.clear();

    m_inputLayout.Reset();
    m_thinkingLayout.Reset();
    m_prevThinkingLayout.Reset();
    m_responseLayout.Reset();
    m_inputFormat.Reset();
    m_thinkingFormat.Reset();
    m_responseFormat.Reset();
    m_closeIconFormat.Reset();
    m_dwriteFactory.Reset();

    m_brush.Reset();
    m_boldBrush.Reset();
    m_codeBrush.Reset();
    m_linkBrush.Reset();
    m_caretCoolGlowBrush.Reset();
    m_caretWarmGlowBrush.Reset();
    m_d2dTargetBitmap.Reset();
    m_d2dContext.Reset();
    m_d2dDevice.Reset();
    m_d2dFactory.Reset();

    m_dcompVisual.Reset();
    m_dcompTarget.Reset();
    m_dcompDevice.Reset();

    m_blurHalf = {};
    m_blurQuarter = {};
    m_blurOut = {};
    m_backdropSharpSRV.Reset();
    m_backdropSharpTex.Reset();

    m_backbufferRTV.Reset();
    m_swapChain.Reset();
    m_cbGlass.Reset();
    m_cbBlur.Reset();
    m_linearClampSampler.Reset();
    m_psLiquidGlass.Reset();
    m_psKawaseUp.Reset();
    m_psKawaseDown.Reset();
    m_vsFullscreen.Reset();
    m_d3dContext.Reset();
    m_d3dDevice.Reset();
}

bool PillRenderer::createDeviceAndShaders() {
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL chosenLevel{};

    HRESULT hr = D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        flags,
        levels,
        ARRAYSIZE(levels),
        D3D11_SDK_VERSION,
        &m_d3dDevice,
        &chosenLevel,
        &m_d3dContext
    );
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            flags,
            levels,
            ARRAYSIZE(levels),
            D3D11_SDK_VERSION,
            &m_d3dDevice,
            &chosenLevel,
            &m_d3dContext
        );
        if (FAILED(hr)) return false;
    }

    auto compileShader = [](const char* entry, const char* target, ComPtr<ID3DBlob>& blob) -> bool {
        ComPtr<ID3DBlob> err;
        HRESULT res = D3DCompile(
            kGlassShadersHLSL,
            std::strlen(kGlassShadersHLSL),
            "glass_shaders.hlsl",
            nullptr,
            nullptr,
            entry,
            target,
            D3DCOMPILE_OPTIMIZATION_LEVEL3,
            0,
            &blob,
            &err
        );
        return SUCCEEDED(res) && blob != nullptr;
    };

    ComPtr<ID3DBlob> vsBlob, psDownBlob, psUpBlob, psGlassBlob;
    if (!compileShader("VS_Fullscreen", "vs_5_0", vsBlob)) return false;
    if (!compileShader("PS_KawaseDown", "ps_5_0", psDownBlob)) return false;
    if (!compileShader("PS_KawaseUp", "ps_5_0", psUpBlob)) return false;
    if (!compileShader("PS_LiquidGlass", "ps_5_0", psGlassBlob)) return false;

    if (FAILED(m_d3dDevice->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vsFullscreen))) return false;
    if (FAILED(m_d3dDevice->CreatePixelShader(psDownBlob->GetBufferPointer(), psDownBlob->GetBufferSize(), nullptr, &m_psKawaseDown))) return false;
    if (FAILED(m_d3dDevice->CreatePixelShader(psUpBlob->GetBufferPointer(), psUpBlob->GetBufferSize(), nullptr, &m_psKawaseUp))) return false;
    if (FAILED(m_d3dDevice->CreatePixelShader(psGlassBlob->GetBufferPointer(), psGlassBlob->GetBufferSize(), nullptr, &m_psLiquidGlass))) return false;

    D3D11_SAMPLER_DESC samp{};
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(m_d3dDevice->CreateSamplerState(&samp, &m_linearClampSampler))) return false;

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    cbDesc.ByteWidth = sizeof(BlurCB);
    if (FAILED(m_d3dDevice->CreateBuffer(&cbDesc, nullptr, &m_cbBlur))) return false;

    cbDesc.ByteWidth = sizeof(GlassCB);
    if (FAILED(m_d3dDevice->CreateBuffer(&cbDesc, nullptr, &m_cbGlass))) return false;

    // Direct2D 1.1 device & context
    D2D1_FACTORY_OPTIONS d2dOpts{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &d2dOpts, &m_d2dFactory))) {
        return false;
    }

    ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(m_d3dDevice.As(&dxgiDevice))) return false;

    if (FAILED(m_d2dFactory->CreateDevice(dxgiDevice.Get(), &m_d2dDevice))) return false;
    if (FAILED(m_d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &m_d2dContext))) return false;
    m_d2dContext->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    m_d2dContext->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    if (FAILED(m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &m_brush))) return false;
    if (FAILED(m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f), &m_boldBrush))) return false;
    if (FAILED(m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(0.60f, 0.88f, 1.0f, 0.96f), &m_codeBrush))) return false;
    if (FAILED(m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(0.52f, 0.79f, 1.0f, 0.98f), &m_linkBrush))) return false;

    // Dual-tone Apple Intelligence glowing caret aura (cool blue-white upper + warm amber-peach lower)
    {
        D2D1_GRADIENT_STOP coolStops[3] = {
            { 0.0f, D2D1::ColorF(0.76f, 0.89f, 1.00f, 0.42f) },
            { 0.45f, D2D1::ColorF(0.58f, 0.78f, 1.00f, 0.16f) },
            { 1.0f, D2D1::ColorF(0.58f, 0.78f, 1.00f, 0.00f) },
        };
        ComPtr<ID2D1GradientStopCollection> coolColl;
        if (SUCCEEDED(m_d2dContext->CreateGradientStopCollection(coolStops, 3, &coolColl))) {
            m_d2dContext->CreateRadialGradientBrush(
                D2D1::RadialGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, 0), 14.0f, 15.0f),
                coolColl.Get(),
                &m_caretCoolGlowBrush
            );
        }

        D2D1_GRADIENT_STOP warmStops[3] = {
            { 0.0f, D2D1::ColorF(1.00f, 0.76f, 0.50f, 0.48f) },
            { 0.45f, D2D1::ColorF(1.00f, 0.62f, 0.34f, 0.18f) },
            { 1.0f, D2D1::ColorF(1.00f, 0.62f, 0.34f, 0.00f) },
        };
        ComPtr<ID2D1GradientStopCollection> warmColl;
        if (SUCCEEDED(m_d2dContext->CreateGradientStopCollection(warmStops, 3, &warmColl))) {
            m_d2dContext->CreateRadialGradientBrush(
                D2D1::RadialGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, 0), 15.0f, 15.0f),
                warmColl.Get(),
                &m_caretWarmGlowBrush
            );
        }
    }

    // DirectComposition
    if (FAILED(DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(&m_dcompDevice)))) return false;
    if (FAILED(m_dcompDevice->CreateTargetForHwnd(m_hwnd, TRUE, &m_dcompTarget))) return false;
    if (FAILED(m_dcompDevice->CreateVisual(&m_dcompVisual))) return false;
    if (FAILED(m_dcompTarget->SetRoot(m_dcompVisual.Get()))) return false;

    return true;
}

bool PillRenderer::createTextFormats() {
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(m_dwriteFactory.GetAddressOf())))) {
        return false;
    }

    ComPtr<IDWriteFontCollection> sysFonts;
    m_dwriteFactory->GetSystemFontCollection(&sysFonts);

    auto pickFont = [&](std::initializer_list<const wchar_t*> candidates, const wchar_t* fallback) -> std::wstring {
        if (sysFonts) {
            for (const wchar_t* name : candidates) {
                UINT32 idx = 0;
                BOOL exists = FALSE;
                if (SUCCEEDED(sysFonts->FindFamilyName(name, &idx, &exists)) && exists) {
                    return name;
                }
            }
        }
        return fallback;
    };

    m_uiFontFamily = pickFont(
        { L"Segoe UI Variable", L"Segoe UI Variable Text", L"Segoe UI Variable Display", L"Inter", L"Roboto", L"Segoe UI" },
        L"Segoe UI"
    );
    m_monoFontFamily = pickFont(
        { L"JetBrainsMono NF", L"Cascadia Code", L"Cascadia Mono", L"Consolas" },
        L"Consolas"
    );

    const wchar_t* fontName = m_uiFontFamily.c_str();

    if (FAILED(m_dwriteFactory->CreateTextFormat(
            fontName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 18.5f, L"en-us", &m_inputFormat))) {
        return false;
    }
    m_inputFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    m_inputFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    if (FAILED(m_dwriteFactory->CreateTextFormat(
            fontName, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 14.5f, L"en-us", &m_thinkingFormat))) {
        return false;
    }
    m_thinkingFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    m_thinkingFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    if (FAILED(m_dwriteFactory->CreateTextFormat(
            fontName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 14.5f, L"en-us", &m_responseFormat))) {
        return false;
    }
    m_responseFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    m_responseFormat->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_PROPORTIONAL, 1.35f, 0.82f);

    if (FAILED(m_dwriteFactory->CreateTextFormat(
            fontName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"en-us", &m_closeIconFormat))) {
        return false;
    }
    m_closeIconFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    m_closeIconFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    return true;
}

bool PillRenderer::createSwapChainAndTargets(UINT physW, UINT physH) {
    physW = std::max(64u, physW);
    physH = std::max(64u, physH);

    m_d2dContext->SetTarget(nullptr);
    m_d2dTargetBitmap.Reset();
    m_backbufferRTV.Reset();
    m_swapChain.Reset();

    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(m_d3dDevice.As(&dxgiDevice))) return false;
    if (FAILED(dxgiDevice->GetAdapter(&adapter))) return false;
    if (FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = physW;
    desc.Height = physH;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Stereo = FALSE;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    if (FAILED(factory->CreateSwapChainForComposition(m_d3dDevice.Get(), &desc, nullptr, &m_swapChain))) {
        return false;
    }

    ComPtr<ID3D11Texture2D> backbuffer;
    if (FAILED(m_swapChain->GetBuffer(0, IID_PPV_ARGS(&backbuffer)))) return false;
    if (FAILED(m_d3dDevice->CreateRenderTargetView(backbuffer.Get(), nullptr, &m_backbufferRTV))) return false;

    ComPtr<IDXGISurface> dxgiSurface;
    if (FAILED(m_swapChain->GetBuffer(0, IID_PPV_ARGS(&dxgiSurface)))) return false;

    D2D1_BITMAP_PROPERTIES1 bmpProps = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f * m_dpiScale,
        96.0f * m_dpiScale
    );
    if (FAILED(m_d2dContext->CreateBitmapFromDxgiSurface(dxgiSurface.Get(), &bmpProps, &m_d2dTargetBitmap))) {
        return false;
    }
    m_d2dContext->SetDpi(96.0f * m_dpiScale, 96.0f * m_dpiScale);
    m_d2dContext->SetTarget(m_d2dTargetBitmap.Get());

    m_dcompVisual->SetContent(m_swapChain.Get());
    m_dcompDevice->Commit();

    // Create backdrop capture texture & Dual-Kawase blur chain
    m_backdropSharpTex.Reset();
    m_backdropSharpSRV.Reset();
    D3D11_TEXTURE2D_DESC bgDesc{};
    bgDesc.Width = physW;
    bgDesc.Height = physH;
    bgDesc.MipLevels = 1;
    bgDesc.ArraySize = 1;
    bgDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    bgDesc.SampleDesc.Count = 1;
    bgDesc.Usage = D3D11_USAGE_DEFAULT;
    bgDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_d3dDevice->CreateTexture2D(&bgDesc, nullptr, &m_backdropSharpTex))) return false;
    if (FAILED(m_d3dDevice->CreateShaderResourceView(m_backdropSharpTex.Get(), nullptr, &m_backdropSharpSRV))) return false;

    m_blurHalf = {};
    m_blurQuarter = {};
    m_blurOut = {};
    m_blurHalf.width = std::max(1u, physW / 2);
    m_blurHalf.height = std::max(1u, physH / 2);
    m_blurQuarter.width = std::max(1u, physW / 4);
    m_blurQuarter.height = std::max(1u, physH / 4);
    m_blurOut.width = std::max(1u, physW / 2);
    m_blurOut.height = std::max(1u, physH / 2);

    if (!createBlurTarget(m_d3dDevice.Get(), m_blurHalf.width, m_blurHalf.height, m_blurHalf.tex, m_blurHalf.rtv, m_blurHalf.srv)) return false;
    if (!createBlurTarget(m_d3dDevice.Get(), m_blurQuarter.width, m_blurQuarter.height, m_blurQuarter.tex, m_blurQuarter.rtv, m_blurQuarter.srv)) return false;
    if (!createBlurTarget(m_d3dDevice.Get(), m_blurOut.width, m_blurOut.height, m_blurOut.tex, m_blurOut.rtv, m_blurOut.srv)) return false;

    m_backdropDirty = true;
    return true;
}

void PillRenderer::updateMonitorGeometry(HMONITOR monitor) {
    if (!monitor) {
        POINT pt{};
        GetCursorPos(&pt);
        monitor = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    }

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(monitor, &mi)) {
        RECT full = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
        mi.rcMonitor = full;
        mi.rcWork = full;
    }

    float newScale = getDpiScaleForMonitor(monitor);
    UINT newPhysW = (UINT)std::round(kCanvasLogicalW * newScale);
    UINT newPhysH = (UINT)std::round(kCanvasLogicalH * newScale);

    bool needRecreate = (newPhysW != m_canvasPhysW || newPhysH != m_canvasPhysH || std::fabs(newScale - m_dpiScale) > 0.01f);

    m_monitor = monitor;
    m_monitorFullRect = mi.rcMonitor;
    m_monitorWorkArea = mi.rcWork;
    m_dpiScale = newScale;
    m_canvasPhysW = newPhysW;
    m_canvasPhysH = newPhysH;

    // Align the sphere spawn pixel-for-pixel with DesktopWarp's exact full-monitor center
    int fullW = m_monitorFullRect.right - m_monitorFullRect.left;
    int fullH = m_monitorFullRect.bottom - m_monitorFullRect.top;
    int centerX = m_monitorFullRect.left + fullW / 2;
    int centerY = m_monitorFullRect.top + fullH / 2;

    int idealTop = centerY - (int)std::round((kShadowPadLogical + kInputPillH * 0.5f) * m_dpiScale);
    int maxTop = m_monitorWorkArea.bottom - (int)m_canvasPhysH - (int)(12.0f * m_dpiScale);
    if (maxTop > m_monitorWorkArea.top) {
        idealTop = std::clamp(idealTop, (int)m_monitorWorkArea.top, maxTop);
    }

    m_canvasScreenLeft = centerX - (int)(m_canvasPhysW / 2);
    m_canvasScreenTop = idealTop;

    if (needRecreate && m_d3dDevice && m_swapChain) {
        createSwapChainAndTargets(m_canvasPhysW, m_canvasPhysH);
    }
}

void PillRenderer::updateWindowPlacement(float pillW, float pillH) {
    // Include generous transparent margin so HWND bounds never clip rounded glass edges during fast shrinks
    float safeW = std::max(pillW, m_prevRenderedPillW);
    float safeH = std::max(pillH, m_prevRenderedPillH);
    float winDipW = std::min(kCanvasLogicalW, safeW + 48.0f);
    float effH = std::max(kInputPillH, safeH);
    float winDipH = std::min(kCanvasLogicalH, effH + 32.0f);

    int physW = std::clamp((int)std::ceil(winDipW * m_dpiScale), 64, (int)m_canvasPhysW);
    int physH = std::clamp((int)std::ceil(winDipH * m_dpiScale), 64, (int)m_canvasPhysH);

    int offsetX = ((int)m_canvasPhysW - physW) / 2;
    int winX = m_canvasScreenLeft + offsetX;
    int winY = m_canvasScreenTop;

    if (winX != m_lastWinX || winY != m_lastWinY || physW != m_lastWinW || physH != m_lastWinH) {
        m_lastWinX = winX;
        m_lastWinY = winY;
        m_lastWinW = physW;
        m_lastWinH = physH;

        SetWindowPos(
            m_hwnd,
            HWND_TOPMOST,
            winX,
            winY,
            physW,
            physH,
            SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS
        );
        m_dcompVisual->SetOffsetX((float)(-offsetX));
        m_dcompVisual->SetOffsetY(0.0f);
        m_dcompDevice->Commit();
    }
}

void PillRenderer::wakeToInput(HMONITOR targetMonitor, bool connectedToBackend) {
    m_backendConnected = connectedToBackend;
    updateMonitorGeometry(targetMonitor);

    m_phase = PillPhase::Input;
    m_inputText.clear();
    m_caretPos = 0;
    m_selectAll = false;
    m_inputScrollX = 0.0f;
    m_caretBlinkTime = 0.0f;
    m_responseRawW.clear();
    m_responseLayout.Reset();
    m_responseScrollY = 0.0f;
    m_responseTargetScrollY = 0.0f;
    m_isStreaming = false;
    m_activeConnector.clear();
    m_iconMorph = 0.0f;

    rebuildInputLayout();

    bool freshWake = !m_windowShown;

    // Spawn from the exact center of the screen as a glass sphere expanding into the pill
    if (freshWake) {
        m_pillW.snap(36.0f);
        m_pillH.snap(36.0f);
        m_cornerR.snap(18.0f);
        m_opacity.snap(0.0f);
        m_thinkingBlend.snap(0.0f);
        m_responseFade.snap(0.0f);
        m_prevRenderedPillW = 36.0f;
        m_prevRenderedPillH = 36.0f;
    }

    // Prime one real desktop capture frame before revealing so frame 1 of both warp & pill already refract!
    RECT captureRect = {
        m_canvasScreenLeft,
        m_canvasScreenTop,
        m_canvasScreenLeft + (int)m_canvasPhysW,
        m_canvasScreenTop + (int)m_canvasPhysH
    };
    bool updated = false;
    m_capture.captureRegion(m_d3dDevice.Get(), m_d3dContext.Get(), m_monitor, captureRect, m_backdropSharpTex.Get(), 32, true, updated);
    if (updated) m_backdropDirty = true;

    updateWindowPlacement(m_pillW.value, m_pillH.value);
    if (!m_windowShown) {
        // Clear backbuffer to pure transparent before showing so zero stale pixels flash during inward pull
        if (m_backbufferRTV && m_swapChain) {
            float clearCol[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            m_d3dContext->ClearRenderTargetView(m_backbufferRTV.Get(), clearCol);
            m_swapChain->Present(0, 0);
        }
        ShowWindow(m_hwnd, SW_SHOW);
        m_windowShown = true;
    }

    // Option A Choreography: on fresh wake, trigger fullscreen DesktopWarp inward pull first,
    // holding the glass sphere hidden until the exact frame the elastic shockwave bursts outward!
    // Keyboard focus is grabbed immediately so early typing during the pull is never lost.
    if (freshWake && m_capture.cachedDesktopSRV() && m_warpOverlay.trigger(m_monitorFullRect, m_hwnd)) {
        m_waitingForWarpBurst = true;
        m_pillW.target = 36.0f;
        m_pillH.target = 36.0f;
        m_cornerR.target = 18.0f;
        m_opacity.target = 0.0f;
        m_thinkingBlend.target = 0.0f;
        m_responseFade.target = 0.0f;
    } else {
        m_waitingForWarpBurst = false;
        m_pillW.velocity = 2200.0f;
        m_pillH.velocity = 160.0f;
        m_pillW.target = kInputPillW;
        m_pillH.target = kInputPillH;
        m_cornerR.target = kInputCornerR;
        m_opacity.target = 1.0f;
        m_thinkingBlend.target = 0.0f;
        m_responseFade.target = 0.0f;
    }

    SetForegroundWindow(m_hwnd);
    SetFocus(m_hwnd);
    QueryPerformanceCounter(&m_lastFrameQpc);
}

void PillRenderer::hideAnimated() {
    m_waitingForWarpBurst = false;
    m_warpOverlay.cancel();
    if (m_phase == PillPhase::Hidden && !m_windowShown) return;
    if (m_pointerDown) {
        m_pointerDown = false;
        m_isDragging = false;
        if (GetCapture() == m_hwnd) ReleaseCapture();
    }
    m_phase = PillPhase::Hidden;
    m_opacity.target = 0.0f;
    m_pillW.target = 36.0f;
    m_pillH.target = 36.0f;
    m_cornerR.target = 18.0f;
    m_thinkingBlend.target = 0.0f;
    m_responseFade.target = 0.0f;
    m_hoverCloseBtn = false;
    m_hoverSendBtn = false;
}

void PillRenderer::hideImmediate() {
    m_waitingForWarpBurst = false;
    m_warpOverlay.cancel();
    m_phase = PillPhase::Hidden;
    m_opacity.snap(0.0f);
    m_thinkingBlend.snap(0.0f);
    m_responseFade.snap(0.0f);
    if (m_windowShown) {
        ShowWindow(m_hwnd, SW_HIDE);
        m_windowShown = false;
    }
    m_lastWinW = 0;
    m_lastWinH = 0;
    m_capture.release();
}

void PillRenderer::enterThinking(const std::string& tag, const std::string& connector) {
    m_waitingForWarpBurst = false;
    m_phase = PillPhase::Thinking;
    m_inputText.clear();
    m_caretPos = 0;
    m_selectAll = false;
    m_inputScrollX = 0.0f;
    m_responseRawW.clear();
    m_responseLayout.Reset();
    m_responseScrollY = 0.0f;
    m_responseTargetScrollY = 0.0f;
    m_isStreaming = false;
    rebuildInputLayout();

    m_statusTagUtf8 = tag.empty() ? "Thinking" : tag;
    m_activeConnector = connector;
    m_prevThinkingLayout.Reset();
    m_statusTextW = formatStatusLabel(utf8_to_wide(m_statusTagUtf8));
    m_statusFade = 1.0f;
    rebuildThinkingLayout();

    float targetW = std::clamp(m_thinkingMeasuredW + 84.0f, 186.0f, 444.0f);
    m_pillW.target = targetW;
    m_pillH.target = kThinkingPillH;
    m_cornerR.target = kThinkingCornerR;
    m_opacity.target = 1.0f;
    m_thinkingBlend.target = 1.0f;
    m_responseFade.target = 0.0f;
}

void PillRenderer::updateStatusTag(const std::string& tag, const std::string& connector) {
    if (m_phase == PillPhase::Hidden) return;
    if (m_phase == PillPhase::Input || m_phase == PillPhase::Responding) {
        // Proactive tool activity or follow-up trigger
        enterThinking(tag, connector);
        return;
    }

    std::wstring nextW = formatStatusLabel(utf8_to_wide(tag.empty() ? "Thinking" : tag));
    if (nextW != m_statusTextW) {
        m_prevThinkingLayout = m_thinkingLayout;
        m_statusTagUtf8 = tag.empty() ? "Thinking" : tag;
        m_statusTextW = nextW;
        m_statusFade = 0.0f;
        rebuildThinkingLayout();
    }
    if (!connector.empty()) {
        m_activeConnector = connector;
    }

    float targetW = std::clamp(m_thinkingMeasuredW + 84.0f, 186.0f, 444.0f);
    m_pillW.target = targetW;
    m_pillH.target = kThinkingPillH;
    m_cornerR.target = kThinkingCornerR;
}

void PillRenderer::beginResponseStream() {
    if (m_phase == PillPhase::Hidden) return;
    m_phase = PillPhase::Responding;
    m_isStreaming = true;
    m_responseScrollY = 0.0f;
    m_responseTargetScrollY = 0.0f;
    m_thinkingBlend.target = 0.0f;
    m_responseFade.target = 1.0f;

    m_pillW.target = kResponsePillW;
    m_cornerR.target = kResponseCornerR;
    float viewportH = std::clamp(m_responseContentH, kResponseMinViewportH, kResponseMaxViewportH);
    m_pillH.target = kResponseTopPad + viewportH + kResponseBottomPad + 1.0f + kFollowupBarH;
}

void PillRenderer::updateResponseText(const std::string& utf8Markdown, bool isFinal) {
    if (m_phase == PillPhase::Hidden) return;
    if (m_phase != PillPhase::Responding) {
        beginResponseStream();
    }

    m_responseRawW = utf8_to_wide(utf8Markdown);
    m_isStreaming = !isFinal;
    rebuildResponseLayout();

    float viewportH = std::clamp(m_responseContentH, kResponseMinViewportH, kResponseMaxViewportH);
    m_pillW.target = kResponsePillW;
    m_pillH.target = kResponseTopPad + viewportH + kResponseBottomPad + 1.0f + kFollowupBarH;
    m_cornerR.target = kResponseCornerR;
    m_thinkingBlend.target = 0.0f;
    m_responseFade.target = 1.0f;
}

void PillRenderer::showErrorText(const std::string& utf8Error) {
    if (m_phase == PillPhase::Hidden) return;
    updateResponseText(utf8Error, true);
}

void PillRenderer::setBackendConnected(bool connected) {
    m_backendConnected = connected;
}

void PillRenderer::triggerCaptureFx(HMONITOR targetMonitor) {
    bool wasIdle = !isAnimating();
    updateMonitorGeometry(targetMonitor);

    // Ensure fresh desktop VRAM texture is available for glass refraction inside the wave arch!
    RECT captureRect = {
        m_canvasScreenLeft,
        m_canvasScreenTop,
        m_canvasScreenLeft + (int)m_canvasPhysW,
        m_canvasScreenTop + (int)m_canvasPhysH
    };
    bool updated = false;
    m_capture.captureRegion(
        m_d3dDevice.Get(),
        m_d3dContext.Get(),
        m_monitor,
        captureRect,
        m_backdropSharpTex.Get(),
        32,
        true,
        updated
    );
    if (updated) m_backdropDirty = true;

    m_captureFx.trigger(m_monitorFullRect, m_windowShown ? m_hwnd : HWND_TOPMOST);
    if (wasIdle) {
        QueryPerformanceCounter(&m_lastFrameQpc);
    }
}

void PillRenderer::parseLiteMarkdown(const std::wstring& src, std::wstring& outPlain, std::vector<MarkdownStyleSpan>& outSpans) {
    outPlain.clear();
    outSpans.clear();
    outPlain.reserve(src.size());

    size_t i = 0;
    bool inCodeFence = false;

    while (i < src.size()) {
        // Line start handling
        size_t lineStart = i;
        size_t lineEnd = src.find(L'\n', i);
        if (lineEnd == std::wstring::npos) lineEnd = src.size();

        std::wstring line = src.substr(lineStart, lineEnd - lineStart);
        if (!line.empty() && line.back() == L'\r') line.pop_back();

        // Check code fence ```
        size_t firstNonSpace = line.find_first_not_of(L" \t");
        if (firstNonSpace != std::wstring::npos && line.compare(firstNonSpace, 3, L"```") == 0) {
            inCodeFence = !inCodeFence;
            i = (lineEnd < src.size()) ? (lineEnd + 1) : lineEnd;
            continue;
        }

        if (inCodeFence) {
            UINT32 startOff = (UINT32)outPlain.size();
            outPlain += line;
            if (lineEnd < src.size()) outPlain.push_back(L'\n');
            MarkdownStyleSpan sp;
            sp.start = startOff;
            sp.length = (UINT32)(outPlain.size() - startOff);
            sp.code = true;
            sp.fontSize = 13.0f;
            outSpans.push_back(sp);
            i = (lineEnd < src.size()) ? (lineEnd + 1) : lineEnd;
            continue;
        }

        // Heading detection (# / ## / ###)
        float headingSize = 0.0f;
        bool headingBold = false;
        size_t p = 0;
        if (firstNonSpace != std::wstring::npos && line[firstNonSpace] == L'#') {
            size_t hashes = 0;
            while (firstNonSpace + hashes < line.size() && line[firstNonSpace + hashes] == L'#') ++hashes;
            if (hashes <= 4 && firstNonSpace + hashes < line.size() && line[firstNonSpace + hashes] == L' ') {
                p = firstNonSpace + hashes + 1;
                headingSize = (hashes == 1) ? 18.0f : (hashes == 2 ? 16.5f : 15.2f);
                headingBold = true;
            }
        } else if (firstNonSpace != std::wstring::npos && line.compare(firstNonSpace, 2, L"- ") == 0) {
            // Convert "- " bullet into clean spaced bullet
            outPlain += line.substr(0, firstNonSpace);
            outPlain += L"\x2022  ";
            p = firstNonSpace + 2;
        }

        UINT32 lineOutStart = (UINT32)outPlain.size();

        // Inline parsing: **bold**, `code`, *italic*, [label](url)
        while (p < line.size()) {
            // Bold **...**
            if (p + 1 < line.size() && line[p] == L'*' && line[p + 1] == L'*') {
                size_t close = line.find(L"**", p + 2);
                if (close != std::wstring::npos) {
                    UINT32 sOff = (UINT32)outPlain.size();
                    outPlain += line.substr(p + 2, close - (p + 2));
                    MarkdownStyleSpan sp;
                    sp.start = sOff;
                    sp.length = (UINT32)(outPlain.size() - sOff);
                    sp.bold = true;
                    outSpans.push_back(sp);
                    p = close + 2;
                    continue;
                }
            }
            // Inline code `...`
            if (line[p] == L'`') {
                size_t close = line.find(L'`', p + 1);
                if (close != std::wstring::npos) {
                    UINT32 sOff = (UINT32)outPlain.size();
                    outPlain += line.substr(p + 1, close - (p + 1));
                    MarkdownStyleSpan sp;
                    sp.start = sOff;
                    sp.length = (UINT32)(outPlain.size() - sOff);
                    sp.code = true;
                    sp.fontSize = 13.5f;
                    outSpans.push_back(sp);
                    p = close + 1;
                    continue;
                }
            }
            // Markdown link [text](url) -> show clean text
            if (line[p] == L'[') {
                size_t mid = line.find(L"](", p + 1);
                if (mid != std::wstring::npos) {
                    size_t endParen = line.find(L')', mid + 2);
                    if (endParen != std::wstring::npos) {
                        UINT32 sOff = (UINT32)outPlain.size();
                        outPlain += line.substr(p + 1, mid - (p + 1));
                        MarkdownStyleSpan sp;
                        sp.start = sOff;
                        sp.length = (UINT32)(outPlain.size() - sOff);
                        sp.bold = true;
                        sp.link = true;
                        outSpans.push_back(sp);
                        p = endParen + 1;
                        continue;
                    }
                }
            }
            // Italic *...*
            if (line[p] == L'*' && (p + 1 < line.size() && line[p + 1] != L' ')) {
                size_t close = line.find(L'*', p + 1);
                if (close != std::wstring::npos && close > p + 1) {
                    UINT32 sOff = (UINT32)outPlain.size();
                    outPlain += line.substr(p + 1, close - (p + 1));
                    MarkdownStyleSpan sp;
                    sp.start = sOff;
                    sp.length = (UINT32)(outPlain.size() - sOff);
                    sp.italic = true;
                    outSpans.push_back(sp);
                    p = close + 1;
                    continue;
                }
            }

            outPlain.push_back(line[p++]);
        }

        if (headingBold && outPlain.size() > lineOutStart) {
            MarkdownStyleSpan sp;
            sp.start = lineOutStart;
            sp.length = (UINT32)(outPlain.size() - lineOutStart);
            sp.bold = true;
            sp.fontSize = headingSize;
            outSpans.push_back(sp);
        }

        if (lineEnd < src.size()) {
            outPlain.push_back(L'\n');
        }
        i = (lineEnd < src.size()) ? (lineEnd + 1) : lineEnd;
    }

    // Trim trailing blank lines
    while (!outPlain.empty() && (outPlain.back() == L'\n' || outPlain.back() == L' ')) {
        outPlain.pop_back();
    }
}

void PillRenderer::rebuildResponseLayout() {
    m_responseLayout.Reset();
    if (!m_dwriteFactory || !m_responseFormat) return;

    std::wstring plain;
    std::vector<MarkdownStyleSpan> spans;
    parseLiteMarkdown(m_responseRawW, plain, spans);
    if (plain.empty()) {
        m_responseContentH = kResponseMinViewportH;
        return;
    }

    float textBoxW = kResponsePillW - kResponseSidePad * 2.0f - 18.0f;
    if (SUCCEEDED(m_dwriteFactory->CreateTextLayout(
            plain.c_str(), (UINT32)plain.size(), m_responseFormat.Get(), textBoxW, 10000.0f, &m_responseLayout))) {
        // Subtle optical tracking refinement via IDWriteTextLayout1
        ComPtr<IDWriteTextLayout1> layout1;
        if (SUCCEEDED(m_responseLayout.As(&layout1))) {
            DWRITE_TEXT_RANGE allRange{ 0, (UINT32)plain.size() };
            layout1->SetCharacterSpacing(-0.12f, 0.0f, 0.0f, allRange);
        }

        for (const auto& sp : spans) {
            if (sp.length == 0 || sp.start >= plain.size()) continue;
            UINT32 len = std::min(sp.length, (UINT32)plain.size() - sp.start);
            DWRITE_TEXT_RANGE range{ sp.start, len };
            if (sp.bold) {
                m_responseLayout->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, range);
                if (m_boldBrush) m_responseLayout->SetDrawingEffect(m_boldBrush.Get(), range);
            }
            if (sp.italic) m_responseLayout->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, range);
            if (sp.code) {
                m_responseLayout->SetFontFamilyName(m_monoFontFamily.c_str(), range);
                if (m_codeBrush) m_responseLayout->SetDrawingEffect(m_codeBrush.Get(), range);
            }
            if (sp.link) {
                m_responseLayout->SetUnderline(TRUE, range);
                if (m_linkBrush) m_responseLayout->SetDrawingEffect(m_linkBrush.Get(), range);
            }
            if (sp.fontSize > 0.0f) m_responseLayout->SetFontSize(sp.fontSize, range);
        }
        DWRITE_TEXT_METRICS metrics{};
        if (SUCCEEDED(m_responseLayout->GetMetrics(&metrics))) {
            m_responseContentH = std::max(kResponseMinViewportH, std::ceil(metrics.height) + 4.0f);
        }
    }
}

void PillRenderer::rebuildInputLayout() {
    m_inputLayout.Reset();
    if (!m_dwriteFactory || !m_inputFormat) return;
    if (m_inputText.empty()) return;

    if (SUCCEEDED(m_dwriteFactory->CreateTextLayout(
        m_inputText.c_str(),
        (UINT32)m_inputText.size(),
        m_inputFormat.Get(),
        10000.0f,
        40.0f,
        &m_inputLayout
    ))) {
        ComPtr<IDWriteTextLayout1> layout1;
        if (SUCCEEDED(m_inputLayout.As(&layout1))) {
            layout1->SetCharacterSpacing(-0.15f, 0.0f, 0.0f, { 0, (UINT32)m_inputText.size() });
        }
    }
}

void PillRenderer::rebuildThinkingLayout() {
    m_thinkingLayout.Reset();
    if (!m_dwriteFactory || !m_thinkingFormat) return;

    if (SUCCEEDED(m_dwriteFactory->CreateTextLayout(
            m_statusTextW.c_str(), (UINT32)m_statusTextW.size(), m_thinkingFormat.Get(), 360.0f, 40.0f, &m_thinkingLayout))) {
        ComPtr<IDWriteTextLayout1> layout1;
        if (SUCCEEDED(m_thinkingLayout.As(&layout1))) {
            layout1->SetCharacterSpacing(-0.12f, 0.0f, 0.0f, { 0, (UINT32)m_statusTextW.size() });
        }
        DWRITE_TEXT_METRICS metrics{};
        if (SUCCEEDED(m_thinkingLayout->GetMetrics(&metrics))) {
            m_thinkingMeasuredW = std::ceil(metrics.widthIncludingTrailingWhitespace);
        }
    }
}

bool PillRenderer::onChar(wchar_t ch) {
    if (m_phase != PillPhase::Input && m_phase != PillPhase::Responding) return false;

    // Ignore control chars handled by WM_KEYDOWN
    if (ch < 0x20 || ch == 0x7F) return false;

    if (m_selectAll) {
        m_inputText.clear();
        m_caretPos = 0;
        m_selectAll = false;
    }

    m_inputText.insert(m_caretPos, 1, ch);
    m_caretPos++;
    m_caretBlinkTime = 0.0f;
    rebuildInputLayout();
    return true;
}

void PillRenderer::pasteFromClipboard() {
    if (!OpenClipboard(m_hwnd)) return;
    HANDLE hData = GetClipboardData(CF_UNICODETEXT);
    if (hData) {
        const wchar_t* psz = static_cast<const wchar_t*>(GlobalLock(hData));
        if (psz) {
            std::wstring pasted(psz);
            GlobalUnlock(hData);
            // Flatten newlines to spaces for single-line command bar
            for (wchar_t& c : pasted) {
                if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
            }
            if (!pasted.empty()) {
                if (m_selectAll) {
                    m_inputText.clear();
                    m_caretPos = 0;
                    m_selectAll = false;
                }
                m_inputText.insert(m_caretPos, pasted);
                m_caretPos += pasted.size();
                m_caretBlinkTime = 0.0f;
                rebuildInputLayout();
            }
        }
    }
    CloseClipboard();
}

void PillRenderer::copyToClipboard() {
    std::wstring toCopy = (!m_inputText.empty() && m_selectAll) ? m_inputText : m_responseRawW;
    if (toCopy.empty()) return;
    if (!OpenClipboard(m_hwnd)) return;
    EmptyClipboard();
    size_t bytes = (toCopy.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hMem) {
        void* dst = GlobalLock(hMem);
        if (dst) {
            std::memcpy(dst, toCopy.c_str(), bytes);
            GlobalUnlock(hMem);
            SetClipboardData(CF_UNICODETEXT, hMem);
        }
    }
    CloseClipboard();
}

bool PillRenderer::onKeyDown(WPARAM vk, std::string& outSubmittedCommand) {
    outSubmittedCommand.clear();
    bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;

    if (m_phase != PillPhase::Input && m_phase != PillPhase::Responding) {
        return false;
    }

    if (ctrl) {
        if (vk == 'A') {
            m_selectAll = !m_inputText.empty();
            m_caretPos = m_inputText.size();
            m_caretBlinkTime = 0.0f;
            return false;
        }
        if (vk == 'V') {
            pasteFromClipboard();
            return false;
        }
        if (vk == 'C') {
            copyToClipboard();
            return false;
        }
        if (vk == 'X' && !m_inputText.empty()) {
            copyToClipboard();
            if (m_selectAll) {
                m_inputText.clear();
                m_caretPos = 0;
                m_selectAll = false;
                rebuildInputLayout();
            }
            return false;
        }
        if (vk == VK_BACK) {
            if (m_selectAll) {
                m_inputText.clear();
                m_caretPos = 0;
                m_selectAll = false;
            } else if (m_caretPos > 0) {
                size_t p = m_caretPos;
                while (p > 0 && m_inputText[p - 1] == L' ') --p;
                while (p > 0 && m_inputText[p - 1] != L' ') --p;
                m_inputText.erase(p, m_caretPos - p);
                m_caretPos = p;
            }
            m_caretBlinkTime = 0.0f;
            rebuildInputLayout();
            return false;
        }
    }

    switch (vk) {
        case VK_RETURN: {
            // Trim whitespace
            std::wstring trimmed = m_inputText;
            while (!trimmed.empty() && iswspace(trimmed.front())) trimmed.erase(trimmed.begin());
            while (!trimmed.empty() && iswspace(trimmed.back())) trimmed.pop_back();
            if (!trimmed.empty()) {
                outSubmittedCommand = wide_to_utf8(trimmed);
                enterThinking("Thinking");
                return true;
            }
            return false;
        }
        case VK_BACK:
            if (m_selectAll) {
                m_inputText.clear();
                m_caretPos = 0;
                m_selectAll = false;
                rebuildInputLayout();
            } else if (m_caretPos > 0) {
                m_inputText.erase(m_caretPos - 1, 1);
                m_caretPos--;
                rebuildInputLayout();
            }
            m_caretBlinkTime = 0.0f;
            return false;

        case VK_DELETE:
            if (m_selectAll) {
                m_inputText.clear();
                m_caretPos = 0;
                m_selectAll = false;
                rebuildInputLayout();
            } else if (m_caretPos < m_inputText.size()) {
                m_inputText.erase(m_caretPos, 1);
                rebuildInputLayout();
            }
            m_caretBlinkTime = 0.0f;
            return false;

        case VK_LEFT:
            m_selectAll = false;
            if (m_caretPos > 0) m_caretPos--;
            m_caretBlinkTime = 0.0f;
            return false;

        case VK_RIGHT:
            m_selectAll = false;
            if (m_caretPos < m_inputText.size()) m_caretPos++;
            m_caretBlinkTime = 0.0f;
            return false;

        case VK_HOME:
            m_selectAll = false;
            m_caretPos = 0;
            m_caretBlinkTime = 0.0f;
            return false;

        case VK_END:
            m_selectAll = false;
            m_caretPos = m_inputText.size();
            m_caretBlinkTime = 0.0f;
            return false;

        case VK_UP:
            if (m_phase == PillPhase::Responding) {
                m_responseTargetScrollY = std::max(0.0f, m_responseTargetScrollY - 48.0f);
            }
            return false;

        case VK_DOWN:
            if (m_phase == PillPhase::Responding) {
                float viewportH = std::clamp(m_responseContentH, kResponseMinViewportH, kResponseMaxViewportH);
                float maxScroll = std::max(0.0f, m_responseContentH - viewportH);
                m_responseTargetScrollY = std::min(maxScroll, m_responseTargetScrollY + 48.0f);
            }
            return false;

        default:
            return false;
    }
}

void PillRenderer::onMouseMove(int clientX, int clientY) {
    if (m_phase == PillPhase::Hidden) return;

    if (m_pointerDown) {
        POINT curPt{};
        GetCursorPos(&curPt);
        int dx = curPt.x - m_dragStartScreenPt.x;
        int dy = curPt.y - m_dragStartScreenPt.y;
        if (!m_isDragging && (std::abs(dx) > 4 || std::abs(dy) > 4)) {
            m_isDragging = true;
            m_hoverCloseBtn = false;
            m_hoverSendBtn = false;
        }
        if (m_isDragging) {
            m_canvasScreenLeft = m_dragStartCanvasLeft + dx;
            m_canvasScreenTop = m_dragStartCanvasTop + dy;
            m_positionDirty = true;

            // Follow monitor dynamically if dragged across displays
            POINT centerPt{
                m_canvasScreenLeft + (int)(m_canvasPhysW / 2),
                m_canvasScreenTop + (int)((kShadowPadLogical + m_pillH.value * 0.5f) * m_dpiScale)
            };
            HMONITOR newMon = MonitorFromPoint(centerPt, MONITOR_DEFAULTTONEAREST);
            if (newMon && newMon != m_monitor) {
                m_monitor = newMon;
                m_backdropDirty = true;
            }
            updateWindowPlacement(m_pillW.value, m_pillH.value);
            return;
        }
    }

    float offsetX = ((float)m_canvasPhysW - (float)m_lastWinW) * 0.5f;
    float cx = ((float)clientX + offsetX) / m_dpiScale;
    float cy = (float)clientY / m_dpiScale;

    float pillW = m_pillW.value;
    float pillH = m_pillH.value;
    float pillLeft = (kCanvasLogicalW - pillW) * 0.5f;
    float pillTop = kShadowPadLogical + std::max(0.0f, (kInputPillH - pillH) * 0.5f);

    // Close button in top-right of Responding pill
    m_hoverCloseBtn = false;
    if (m_phase == PillPhase::Responding) {
        float btnX = pillLeft + pillW - 22.0f;
        float btnY = pillTop + 20.0f;
        float dx = cx - btnX;
        float dy = cy - btnY;
        m_hoverCloseBtn = (dx * dx + dy * dy) <= (14.0f * 14.0f);
    }

    // Send button on right side of input bar
    m_hoverSendBtn = false;
    if ((m_phase == PillPhase::Input || m_phase == PillPhase::Responding) && !m_inputText.empty()) {
        float barCenterY = (m_phase == PillPhase::Input)
            ? (pillTop + pillH * 0.5f)
            : (pillTop + pillH - kFollowupBarH * 0.5f);
        float btnX = pillLeft + pillW - 26.0f;
        float dx = cx - btnX;
        float dy = cy - barCenterY;
        m_hoverSendBtn = (dx * dx + dy * dy) <= (15.0f * 15.0f);
    }
}

bool PillRenderer::onMouseDown(int clientX, int clientY, std::string& outSubmittedCommand, bool& outRequestSleep) {
    outSubmittedCommand.clear();
    outRequestSleep = false;
    onMouseMove(clientX, clientY);

    if (m_hoverCloseBtn && m_phase == PillPhase::Responding) {
        outRequestSleep = true;
        return false;
    }

    if (m_hoverSendBtn && !m_inputText.empty()) {
        return onKeyDown(VK_RETURN, outSubmittedCommand);
    }

    // Arm drag on left mouse press (smooth non-blocking live-refracting drag)
    m_pointerDown = true;
    m_isDragging = false;
    GetCursorPos(&m_dragStartScreenPt);
    m_dragStartCanvasLeft = m_canvasScreenLeft;
    m_dragStartCanvasTop = m_canvasScreenTop;
    SetCapture(m_hwnd);
    return false;
}

void PillRenderer::onMouseUp(int clientX, int clientY) {
    bool wasDragging = m_isDragging;
    if (m_pointerDown) {
        m_pointerDown = false;
        m_isDragging = false;
        if (GetCapture() == m_hwnd) {
            ReleaseCapture();
        }
    }

    // If it was a regular click (not a drag), place the caret in the input bar cleanly
    if (!wasDragging && (m_phase == PillPhase::Input || m_phase == PillPhase::Responding)) {
        m_selectAll = false;
        m_caretBlinkTime = 0.0f;
        if (m_inputLayout) {
            float offsetX = ((float)m_canvasPhysW - (float)m_lastWinW) * 0.5f;
            float cx = ((float)clientX + offsetX) / m_dpiScale;
            float pillLeft = (kCanvasLogicalW - m_pillW.value) * 0.5f;
            float textStartX = pillLeft + 32.0f - m_inputScrollX;
            BOOL isTrailing = FALSE, isInside = FALSE;
            DWRITE_HIT_TEST_METRICS htm{};
            if (SUCCEEDED(m_inputLayout->HitTestPoint(cx - textStartX, 10.0f, &isTrailing, &isInside, &htm))) {
                m_caretPos = std::min(m_inputText.size(), (size_t)(htm.textPosition + (isTrailing ? 1 : 0)));
            }
        }
    }
}

void PillRenderer::onCaptureChanged() {
    m_pointerDown = false;
    m_isDragging = false;
}

void PillRenderer::onMouseWheel(int delta) {
    if (m_phase != PillPhase::Responding) return;
    float viewportH = std::clamp(m_responseContentH, kResponseMinViewportH, kResponseMaxViewportH);
    float maxScroll = std::max(0.0f, m_responseContentH - viewportH);
    if (maxScroll <= 0.5f) return;

    float step = -((float)delta / (float)WHEEL_DELTA) * 56.0f;
    m_responseTargetScrollY = std::clamp(m_responseTargetScrollY + step, 0.0f, maxScroll);
}

void PillRenderer::onMouseLeave() {
    m_hoverCloseBtn = false;
    m_hoverSendBtn = false;
}

void PillRenderer::runDualKawaseBlur() {
    if (!m_d3dContext || !m_backdropSharpSRV) return;

    auto drawBlurPass = [&](ID3D11ShaderResourceView* srcSRV, BlurTarget& dst, ID3D11PixelShader* ps, float offset) {
        D3D11_VIEWPORT vp{};
        vp.Width = (float)dst.width;
        vp.Height = (float)dst.height;
        vp.MaxDepth = 1.0f;

        ID3D11RenderTargetView* rtv = dst.rtv.Get();
        m_d3dContext->OMSetRenderTargets(1, &rtv, nullptr);
        m_d3dContext->RSSetViewports(1, &vp);

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(m_d3dContext->Map(m_cbBlur.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            auto* cb = static_cast<BlurCB*>(mapped.pData);
            cb->texelSize[0] = 1.0f / (float)dst.width;
            cb->texelSize[1] = 1.0f / (float)dst.height;
            cb->offset = offset;
            cb->pad = 0.0f;
            m_d3dContext->Unmap(m_cbBlur.Get(), 0);
        }

        ID3D11Buffer* cbs[] = { m_cbBlur.Get() };
        ID3D11SamplerState* samps[] = { m_linearClampSampler.Get() };
        ID3D11ShaderResourceView* srvs[] = { srcSRV };

        m_d3dContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_d3dContext->IASetInputLayout(nullptr);
        m_d3dContext->VSSetShader(m_vsFullscreen.Get(), nullptr, 0);
        m_d3dContext->PSSetShader(ps, nullptr, 0);
        m_d3dContext->PSSetConstantBuffers(0, 1, cbs);
        m_d3dContext->PSSetSamplers(0, 1, samps);
        m_d3dContext->PSSetShaderResources(0, 1, srvs);
        m_d3dContext->Draw(3, 0);

        ID3D11ShaderResourceView* nullSRV[] = { nullptr };
        m_d3dContext->PSSetShaderResources(0, 1, nullSRV);
    };

    // Super slight 2-pass half-res blur (softens background text edges without getting soupy)
    drawBlurPass(m_backdropSharpSRV.Get(), m_blurHalf, m_psKawaseDown.Get(), 0.75f);
    drawBlurPass(m_blurHalf.srv.Get(), m_blurOut, m_psKawaseUp.Get(), 0.75f);

    ID3D11RenderTargetView* nullRTV[] = { nullptr };
    m_d3dContext->OMSetRenderTargets(1, nullRTV, nullptr);
}

void PillRenderer::renderGlassPass(float pillW, float pillH, float cornerR, float opacity, float thinkingAmt) {
    float clearCol[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    m_d3dContext->ClearRenderTargetView(m_backbufferRTV.Get(), clearCol);

    D3D11_VIEWPORT vp{};
    vp.Width = (float)m_canvasPhysW;
    vp.Height = (float)m_canvasPhysH;
    vp.MaxDepth = 1.0f;

    ID3D11RenderTargetView* rtv = m_backbufferRTV.Get();
    m_d3dContext->OMSetRenderTargets(1, &rtv, nullptr);
    m_d3dContext->RSSetViewports(1, &vp);
    m_d3dContext->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);

    float pillTop = kShadowPadLogical + std::max(0.0f, (kInputPillH - pillH) * 0.5f);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(m_d3dContext->Map(m_cbGlass.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        auto* cb = static_cast<GlassCB*>(mapped.pData);
        cb->canvasSize[0] = (float)m_canvasPhysW;
        cb->canvasSize[1] = (float)m_canvasPhysH;
        cb->pillCenter[0] = (kCanvasLogicalW * 0.5f) * m_dpiScale;
        cb->pillCenter[1] = (pillTop + pillH * 0.5f) * m_dpiScale;
        cb->pillHalfSize[0] = (pillW * 0.5f) * m_dpiScale;
        cb->pillHalfSize[1] = (pillH * 0.5f) * m_dpiScale;
        cb->cornerRadius = cornerR * m_dpiScale;
        cb->opacity = opacity;
        cb->time = m_elapsedTime;
        cb->thinking = thinkingAmt;
        cb->hasBackdrop = m_capture.hasValidFrame() ? 1.0f : 0.0f;
        cb->dpiScale = m_dpiScale;
        m_d3dContext->Unmap(m_cbGlass.Get(), 0);
    }

    ID3D11Buffer* cbs[] = { m_cbGlass.Get() };
    ID3D11SamplerState* samps[] = { m_linearClampSampler.Get() };
    ID3D11ShaderResourceView* srvs[] = { m_backdropSharpSRV.Get(), m_blurOut.srv.Get() };

    m_d3dContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_d3dContext->IASetInputLayout(nullptr);
    m_d3dContext->VSSetShader(m_vsFullscreen.Get(), nullptr, 0);
    m_d3dContext->PSSetShader(m_psLiquidGlass.Get(), nullptr, 0);
    m_d3dContext->PSSetConstantBuffers(0, 1, cbs);
    m_d3dContext->PSSetSamplers(0, 1, samps);
    m_d3dContext->PSSetShaderResources(0, 2, srvs);
    m_d3dContext->Draw(3, 0);

    ID3D11ShaderResourceView* nullSRVs[2] = { nullptr, nullptr };
    m_d3dContext->PSSetShaderResources(0, 2, nullSRVs);
    ID3D11RenderTargetView* nullRTV[] = { nullptr };
    m_d3dContext->OMSetRenderTargets(1, nullRTV, nullptr);
}

void PillRenderer::renderUiOverlay(float pillW, float pillH, float cornerR, float opacity) {
    if (opacity <= 0.02f) return;

    m_d2dContext->BeginDraw();

    float pillLeft = (kCanvasLogicalW - pillW) * 0.5f;
    float pillTop = kShadowPadLogical + std::max(0.0f, (kInputPillH - pillH) * 0.5f);

    // Clip all UI elements strictly inside the glass pill rounded rect
    ComPtr<ID2D1RoundedRectangleGeometry> pillClipGeom;
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
        D2D1::RectF(pillLeft + 1.0f, pillTop + 1.0f, pillLeft + pillW - 1.0f, pillTop + pillH - 1.0f),
        std::max(0.0f, cornerR - 1.0f),
        std::max(0.0f, cornerR - 1.0f)
    );
    m_d2dFactory->CreateRoundedRectangleGeometry(rr, &pillClipGeom);
    if (pillClipGeom) {
        m_d2dContext->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), pillClipGeom.Get()), nullptr);
    }

    auto drawGlowingCaret = [&](float cxPos, float centerY, float caretAlpha) {
        if (caretAlpha <= 0.01f) return;
        // Cool upper halo + warm amber lower halo (Apple Spotlight Intelligence cursor)
        if (m_caretCoolGlowBrush) {
            m_caretCoolGlowBrush->SetCenter(D2D1::Point2F(cxPos + 1.0f, centerY - 5.5f));
            m_caretCoolGlowBrush->SetRadiusX(14.0f);
            m_caretCoolGlowBrush->SetRadiusY(14.5f);
            m_caretCoolGlowBrush->SetOpacity(caretAlpha);
            m_d2dContext->FillEllipse(
                D2D1::Ellipse(D2D1::Point2F(cxPos + 1.0f, centerY - 5.5f), 14.0f, 14.5f),
                m_caretCoolGlowBrush.Get()
            );
        }
        if (m_caretWarmGlowBrush) {
            m_caretWarmGlowBrush->SetCenter(D2D1::Point2F(cxPos + 1.0f, centerY + 6.5f));
            m_caretWarmGlowBrush->SetRadiusX(14.5f);
            m_caretWarmGlowBrush->SetRadiusY(14.5f);
            m_caretWarmGlowBrush->SetOpacity(caretAlpha);
            m_d2dContext->FillEllipse(
                D2D1::Ellipse(D2D1::Point2F(cxPos + 1.0f, centerY + 6.5f), 14.5f, 14.5f),
                m_caretWarmGlowBrush.Get()
            );
        }
        // Crisp luminous white rounded vertical caret bar
        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, std::min(1.0f, caretAlpha * 1.05f)));
        m_d2dContext->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(cxPos, centerY - 11.5f, cxPos + 2.0f, centerY + 11.5f), 1.0f, 1.0f),
            m_brush.Get()
        );
    };

    auto drawInputBar = [&](float barTop, float barH, const wchar_t* placeholder, float alphaScale) {
        float a = opacity * alphaScale;
        if (a <= 0.01f) return;

        float centerY = barTop + barH * 0.5f;

        float textLeft = pillLeft + 32.0f;
        float textRight = pillLeft + pillW - (m_inputText.empty() ? 28.0f : 50.0f);
        float textBoxW = std::max(40.0f, textRight - textLeft);

        // Allow caret glow to breathe slightly left of textLeft without clipping
        m_d2dContext->PushAxisAlignedClip(
            D2D1::RectF(textLeft - 16.0f, barTop + 2.0f, textRight, barTop + barH - 2.0f),
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE
        );

        if (m_inputText.empty()) {
            // Soft Apple neutral-gray placeholder
            m_brush->SetColor(D2D1::ColorF(0.86f, 0.87f, 0.90f, 0.54f * a));
            m_d2dContext->DrawText(
                placeholder,
                (UINT32)std::wcslen(placeholder),
                m_inputFormat.Get(),
                D2D1::RectF(textLeft + 2.0f, barTop, textRight, barTop + barH),
                m_brush.Get(),
                D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT
            );

            // Signature glowing Apple caret right at the start of "Ask Aiden"
            float caretAlpha = (0.55f + 0.45f * std::cos(m_caretBlinkTime * 4.8f)) * a;
            drawGlowingCaret(textLeft - 0.5f, centerY, caretAlpha);
        } else if (m_inputLayout) {
            // Compute caret X to keep caret visible inside text box
            FLOAT caretX = 0.0f, caretY = 0.0f;
            DWRITE_HIT_TEST_METRICS htm{};
            if (m_caretPos > 0) {
                m_inputLayout->HitTestTextPosition((UINT32)(m_caretPos - 1), TRUE, &caretX, &caretY, &htm);
            } else {
                m_inputLayout->HitTestTextPosition(0, FALSE, &caretX, &caretY, &htm);
            }

            if (caretX - m_inputScrollX > textBoxW - 6.0f) {
                m_inputScrollX = caretX - (textBoxW - 6.0f);
            } else if (caretX - m_inputScrollX < 0.0f) {
                m_inputScrollX = std::max(0.0f, caretX - 12.0f);
            }

            if (m_selectAll) {
                DWRITE_TEXT_METRICS tm{};
                m_inputLayout->GetMetrics(&tm);
                m_brush->SetColor(D2D1::ColorF(0.45f, 0.75f, 1.0f, 0.28f * a));
                m_d2dContext->FillRoundedRectangle(
                    D2D1::RoundedRect(
                        D2D1::RectF(textLeft - m_inputScrollX, centerY - 12.0f,
                                    textLeft - m_inputScrollX + tm.widthIncludingTrailingWhitespace + 2.0f, centerY + 12.0f),
                        4.0f, 4.0f),
                    m_brush.Get()
                );
            }

            m_brush->SetColor(D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.96f * a));
            m_d2dContext->DrawTextLayout(
                D2D1::Point2F(textLeft - m_inputScrollX, centerY - 20.0f),
                m_inputLayout.Get(),
                m_brush.Get(),
                D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT
            );

            float caretAlpha = (m_caretBlinkTime < 0.45f)
                ? a
                : ((0.55f + 0.45f * std::cos((m_caretBlinkTime - 0.45f) * 5.2f)) * a);
            float cxPos = textLeft - m_inputScrollX + caretX;
            drawGlowingCaret(cxPos, centerY, caretAlpha);
        }

        m_d2dContext->PopAxisAlignedClip();

        // Send arrow pill button on the right when text is entered
        if (!m_inputText.empty()) {
            float btnX = pillLeft + pillW - 28.0f;
            float btnR = 14.0f;
            m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (m_hoverSendBtn ? 0.26f : 0.14f) * a));
            m_d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(btnX, centerY), btnR, btnR), m_brush.Get());

            m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.92f * a));
            m_d2dContext->DrawLine(D2D1::Point2F(btnX, centerY + 4.5f), D2D1::Point2F(btnX, centerY - 4.5f), m_brush.Get(), 1.7f);
            m_d2dContext->DrawLine(D2D1::Point2F(btnX - 3.8f, centerY - 0.8f), D2D1::Point2F(btnX, centerY - 4.8f), m_brush.Get(), 1.7f);
            m_d2dContext->DrawLine(D2D1::Point2F(btnX + 3.8f, centerY - 0.8f), D2D1::Point2F(btnX, centerY - 4.8f), m_brush.Get(), 1.7f);
        }
    };

    // -------------------------------------------------------------------------
    // 1. INPUT PHASE ("Ask Aiden")
    // -------------------------------------------------------------------------
    if (m_phase == PillPhase::Input) {
        float inputReveal = std::clamp((pillW - 140.0f) / 140.0f, 0.0f, 1.0f);
        drawInputBar(pillTop, pillH, L"Ask Aiden", inputReveal);
    }

    // -------------------------------------------------------------------------
    // 2. THINKING PHASE (Apple Constellation Spinner + Connector Icons + Status)
    // -------------------------------------------------------------------------
    if (m_phase == PillPhase::Thinking) {
        float centerY = pillTop + pillH * 0.5f;
        float iconCX = pillLeft + 27.0f;

        ID2D1Bitmap* connBmp = m_icons.resolveConnectorIcon(m_statusTagUtf8, m_activeConnector);

        // Draw Apple 8-dot Constellation Spinner (scales down/fades out smoothly if connector icon is active)
        float constAlpha = opacity * (1.0f - m_iconMorph);
        if (constAlpha > 0.02f) {
            float orbitR = 7.4f * (1.0f - 0.45f * m_iconMorph);
            float baseAngle = m_elapsedTime * 3.1f;
            for (int k = 0; k < 8; ++k) {
                float theta = baseAngle + (float)k * (3.14159265f * 2.0f / 8.0f);
                // Travelling luminance wave around the 8 dots
                float wave = 0.28f + 0.72f * std::pow(0.5f + 0.5f * std::sin(m_elapsedTime * 5.2f - (float)k * 0.78f), 1.6f);
                float dotR = (1.35f + 0.65f * wave) * (1.0f - 0.35f * m_iconMorph);
                float dx = iconCX + std::cos(theta) * orbitR;
                float dy = centerY + std::sin(theta) * orbitR;
                m_brush->SetColor(D2D1::ColorF(0.95f, 0.98f, 1.0f, wave * constAlpha));
                m_d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dx, dy), dotR, dotR), m_brush.Get());
            }
        }

        // Draw Connector Icon with gentle sine breath when active
        if (connBmp && m_iconMorph > 0.02f) {
            float breath = 1.0f + 0.06f * std::sin(m_elapsedTime * 3.8f);
            float halfSz = 10.5f * (0.65f + 0.35f * m_iconMorph) * breath;
            D2D1_RECT_F iconRect = D2D1::RectF(iconCX - halfSz, centerY - halfSz, iconCX + halfSz, centerY + halfSz);
            m_d2dContext->DrawBitmap(connBmp, iconRect, opacity * m_iconMorph, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }

        // Animated status label with clean crossfade (no shiny shimmer)
        float textX = pillLeft + 48.0f;
        if (m_prevThinkingLayout && m_statusFade < 0.98f) {
            float outAlpha = (1.0f - m_statusFade) * opacity * 0.85f;
            float slideOut = -m_statusFade * 5.0f;
            m_brush->SetColor(D2D1::ColorF(0.95f, 0.97f, 1.0f, outAlpha));
            m_d2dContext->DrawTextLayout(
                D2D1::Point2F(textX, centerY - 20.0f + slideOut),
                m_prevThinkingLayout.Get(),
                m_brush.Get(),
                D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT
            );
        }
        if (m_thinkingLayout) {
            float inAlpha = m_statusFade * opacity * 0.95f;
            float slideIn = (1.0f - m_statusFade) * 5.0f;
            m_brush->SetColor(D2D1::ColorF(0.96f, 0.98f, 1.0f, inAlpha));
            m_d2dContext->DrawTextLayout(
                D2D1::Point2F(textX, centerY - 20.0f + slideIn),
                m_thinkingLayout.Get(),
                m_brush.Get(),
                D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT
            );
        }
    }

    // -------------------------------------------------------------------------
    // 3. RESPONDING PHASE (Dynamic Response Body + Follow-Up Command Bar Below)
    // -------------------------------------------------------------------------
    if (m_phase == PillPhase::Responding) {
        float respAlpha = opacity * std::clamp(m_responseFade.value, 0.0f, 1.0f);
        float barTop = pillTop + pillH - kFollowupBarH;
        float viewportTop = pillTop + kResponseTopPad;
        float viewportBottom = std::max(viewportTop + 20.0f, barTop - kResponseBottomPad);
        float viewportH = viewportBottom - viewportTop;

        // Top-right subtle close (×) button
        {
            float btnX = pillLeft + pillW - 22.0f;
            float btnY = pillTop + 20.0f;
            if (m_hoverCloseBtn) {
                m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f * respAlpha));
                m_d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(btnX, btnY), 12.0f, 12.0f), m_brush.Get());
            }
            m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (m_hoverCloseBtn ? 0.92f : 0.42f) * respAlpha));
            m_d2dContext->DrawLine(D2D1::Point2F(btnX - 4.0f, btnY - 4.0f), D2D1::Point2F(btnX + 4.0f, btnY + 4.0f), m_brush.Get(), 1.6f);
            m_d2dContext->DrawLine(D2D1::Point2F(btnX + 4.0f, btnY - 4.0f), D2D1::Point2F(btnX - 4.0f, btnY + 4.0f), m_brush.Get(), 1.6f);
        }

        // Scrollable response viewport
        m_d2dContext->PushAxisAlignedClip(
            D2D1::RectF(pillLeft + 6.0f, viewportTop, pillLeft + pillW - 6.0f, viewportBottom),
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE
        );
        if (m_responseLayout) {
            if (m_boldBrush) m_boldBrush->SetOpacity(respAlpha);
            if (m_codeBrush) m_codeBrush->SetOpacity(respAlpha);
            if (m_linkBrush) m_linkBrush->SetOpacity(respAlpha);
            m_brush->SetColor(D2D1::ColorF(0.95f, 0.97f, 1.0f, 0.91f * respAlpha));
            m_d2dContext->DrawTextLayout(
                D2D1::Point2F(pillLeft + kResponseSidePad, viewportTop - m_responseScrollY),
                m_responseLayout.Get(),
                m_brush.Get(),
                D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT
            );
        }
        m_d2dContext->PopAxisAlignedClip();

        // Delicate frosted scrollbar thumb if response overflows viewport
        if (m_responseContentH > viewportH + 4.0f) {
            float maxScroll = m_responseContentH - viewportH;
            float thumbH = std::max(28.0f, viewportH * (viewportH / m_responseContentH));
            float scrollFrac = (maxScroll > 0.0f) ? std::clamp(m_responseScrollY / maxScroll, 0.0f, 1.0f) : 0.0f;
            float thumbTop = viewportTop + scrollFrac * (viewportH - thumbH);
            float trackX = pillLeft + pillW - 9.0f;

            m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.24f * respAlpha));
            m_d2dContext->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(trackX, thumbTop, trackX + 3.2f, thumbTop + thumbH), 1.6f, 1.6f),
                m_brush.Get()
            );
        }

        // Translucent hairline divider above follow-up bar
        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f * respAlpha));
        m_d2dContext->DrawLine(
            D2D1::Point2F(pillLeft + 16.0f, barTop),
            D2D1::Point2F(pillLeft + pillW - 16.0f, barTop),
            m_brush.Get(),
            1.0f
        );

        // Follow-up command bar right below the response
        drawInputBar(barTop, kFollowupBarH, L"Ask a follow-up...", respAlpha);
    }

    if (pillClipGeom) {
        m_d2dContext->PopLayer();
    }

    m_d2dContext->EndDraw();
}

bool PillRenderer::tickAndRender() {
    if (!isAnimating()) {
        return false;
    }

    LARGE_INTEGER nowQpc{};
    QueryPerformanceCounter(&nowQpc);
    float dt = (float)(nowQpc.QuadPart - m_lastFrameQpc.QuadPart) / (float)m_qpcFreq.QuadPart;
    m_lastFrameQpc = nowQpc;
    dt = std::clamp(dt, 0.001f, 0.033f);

    bool pillActive = (m_windowShown || m_phase != PillPhase::Hidden);

    if (m_captureFx.isActive()) {
        if (!pillActive) {
            // Keep desktop SRV live while standalone CaptureFx plays
            RECT captureRect = {
                m_canvasScreenLeft,
                m_canvasScreenTop,
                m_canvasScreenLeft + (int)m_canvasPhysW,
                m_canvasScreenTop + (int)m_canvasPhysH
            };
            bool updated = false;
            m_capture.captureRegion(
                m_d3dDevice.Get(),
                m_d3dContext.Get(),
                m_monitor,
                captureRect,
                m_backdropSharpTex.Get(),
                0,
                false,
                updated
            );
        }
        m_captureFx.tickAndRender(dt, m_capture.cachedDesktopSRV(), !pillActive);
        if (!pillActive && !m_captureFx.isActive()) {
            m_capture.release();
        }
    }

    if (!pillActive) {
        return m_captureFx.isActive();
    }

    m_elapsedTime += dt;
    m_caretBlinkTime += dt;

    // Capture live desktop pixels once per frame (shared by both WarpOverlay & PillRenderer!)
    RECT captureRect = {
        m_canvasScreenLeft,
        m_canvasScreenTop,
        m_canvasScreenLeft + (int)m_canvasPhysW,
        m_canvasScreenTop + (int)m_canvasPhysH
    };
    bool backdropUpdated = false;
    bool needRecrop = m_positionDirty || m_backdropDirty;
    m_capture.captureRegion(
        m_d3dDevice.Get(),
        m_d3dContext.Get(),
        m_monitor,
        captureRect,
        m_backdropSharpTex.Get(),
        0,
        needRecrop,
        backdropUpdated
    );
    m_positionDirty = false;
    if (backdropUpdated || m_backdropDirty) {
        if (m_capture.hasValidFrame()) {
            runDualKawaseBlur();
        }
        m_backdropDirty = false;
    }

    // Advance & render fullscreen DesktopWarp wake overlay behind the pill
    if (m_warpOverlay.isActive()) {
        bool justStartedRelease = false;
        m_warpOverlay.tickAndRender(dt, m_capture.cachedDesktopSRV(), justStartedRelease);

        // Option A climax: right as inward pull snaps back into the outward shockwave ripple,
        // burst the glass sphere out of the exact center of the screen with an exaggerated elastic stretch!
        if (justStartedRelease && m_waitingForWarpBurst) {
            m_waitingForWarpBurst = false;
            m_pillW.snap(36.0f);
            m_pillH.snap(36.0f);
            m_cornerR.snap(18.0f);
            m_pillW.velocity = 2550.0f; // Exaggerated horizontal shockwave stretch (~655px peak before snapping back!)
            m_pillH.velocity = 180.0f;
            m_opacity.snap(0.22f);

            m_pillW.target = kInputPillW;
            m_pillH.target = kInputPillH;
            m_cornerR.target = kInputCornerR;
            m_opacity.target = 1.0f;
        }
    } else if (m_waitingForWarpBurst) {
        // Safety fallback if warp cancelled/finished early
        m_waitingForWarpBurst = false;
        m_pillW.velocity = 2200.0f;
        m_pillW.target = kInputPillW;
        m_pillH.target = kInputPillH;
        m_cornerR.target = kInputCornerR;
        m_opacity.target = 1.0f;
    }

    // Volume-preserving liquid squash-and-stretch while the Input pill overshoots wide
    if (m_phase == PillPhase::Input && !m_waitingForWarpBurst) {
        float overW = std::max(0.0f, m_pillW.value - kInputPillW);
        float stretchedH = std::clamp(kInputPillH - overW * 0.088f, 44.0f, kInputPillH);
        m_pillH.target = stretchedH;
        m_cornerR.target = stretchedH * 0.5f;
    }

    // Step spring animations (lively underdamped stretch for Input bloom, smooth collapse on hide)
    float wStiff = (m_phase == PillPhase::Input) ? 255.0f : (m_phase == PillPhase::Hidden ? 360.0f : 300.0f);
    float wDamp  = (m_phase == PillPhase::Input) ? 12.5f  : (m_phase == PillPhase::Hidden ? 28.0f  : 21.0f);
    float hStiff = (m_phase == PillPhase::Input) ? 270.0f : (m_phase == PillPhase::Hidden ? 360.0f : 300.0f);
    float hDamp  = (m_phase == PillPhase::Input) ? 14.0f  : (m_phase == PillPhase::Hidden ? 28.0f  : 21.0f);

    m_pillW.step(dt, wStiff, wDamp);
    m_pillH.step(dt, hStiff, hDamp);
    m_cornerR.step(dt, hStiff, hDamp);
    m_opacity.step(dt, (m_phase == PillPhase::Hidden) ? 340.0f : 380.0f, (m_phase == PillPhase::Hidden) ? 28.0f : 30.0f);
    m_thinkingBlend.step(dt, 240.0f, 22.0f);
    m_responseFade.step(dt, 260.0f, 24.0f);

    // Ensure capsule/sphere corner radius never lags behind shrinking width/height on hide
    if (m_phase == PillPhase::Hidden) {
        m_cornerR.value = std::min(m_pillW.value, m_pillH.value) * 0.5f;
    }

    // Smooth status label fade & connector icon morph
    if (m_statusFade < 1.0f) {
        m_statusFade = std::min(1.0f, m_statusFade + dt * 6.5f);
        if (m_statusFade >= 1.0f) m_prevThinkingLayout.Reset();
    }
    bool hasConnIcon = (m_phase == PillPhase::Thinking) &&
                       (m_icons.resolveConnectorIcon(m_statusTagUtf8, m_activeConnector) != nullptr);
    float iconTarget = hasConnIcon ? 1.0f : 0.0f;
    m_iconMorph += (iconTarget - m_iconMorph) * std::min(1.0f, dt * 11.0f);

    // Smooth response scrolling
    m_responseScrollY += (m_responseTargetScrollY - m_responseScrollY) * std::min(1.0f, dt * 16.0f);

    // If fully faded out while Hidden, park completely (0% CPU/GPU)
    if (m_phase == PillPhase::Hidden && m_opacity.value <= 0.01f) {
        hideImmediate();
        return false;
    }

    // Update tight-fit HWND placement + DirectComposition offset (zero swapchain resize!)
    updateWindowPlacement(m_pillW.value, m_pillH.value);

    // 1. D3D11 Refractive Liquid Glass pass
    renderGlassPass(
        m_pillW.value,
        m_pillH.value,
        m_cornerR.value,
        std::clamp(m_opacity.value, 0.0f, 1.0f),
        std::clamp(m_thinkingBlend.value, 0.0f, 1.0f)
    );

    // 2. Direct2D / DirectWrite crisp UI overlay pass
    renderUiOverlay(
        m_pillW.value,
        m_pillH.value,
        m_cornerR.value,
        std::clamp(m_opacity.value, 0.0f, 1.0f)
    );

    // Present synced to VSync (smooth 60/120Hz with zero tearing)
    m_swapChain->Present(1, 0);
    m_prevRenderedPillW = m_pillW.value;
    m_prevRenderedPillH = m_pillH.value;
    return true;
}
