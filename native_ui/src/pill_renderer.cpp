#include "pill_renderer.h"
#include "glass_shaders.h"

#include <d3dcompiler.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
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
    float pill2Center[2];
    float pill2HalfSize[2];
    float pill2CornerR;
    float pill2Opacity;
    float bottomWarp;
    float pad2;
};

struct ResponseCompCB {
    float canvasSize[2];
    float pillCenter[2];
    float pillHalfSize[2];
    float cornerRadius;
    float dpiScale;
    float pill2Center[2];
    float pill2HalfSize[2];
    float pill2CornerR;
    float pill2Opacity;
    float bottomWarp;
    float respAlpha;
    float viewportTop;
    float viewportBottom;
    float hasBackdrop;
    float reveal;
    float revealSpan;
    float pad3[3];
};
static_assert(sizeof(ResponseCompCB) == 96, "ResponseCompCB must be 96 bytes");

struct alignas(16) LiveGlowCB {
    float canvasSize[2];
    float pillCenter[2];
    float pillHalfSize[2];
    float cornerR;
    float dpiScale;
    float time;
    float alpha;
    float userLevel;
    float aiLevel;
    float clipTop;
    float clipBot;
    float spread;
    float heightBoost;
    float glowBandH;
    float hoverAmt;
    float hoverXNorm;
    float rippleAmt;
    float rippleXNorm;
    float pad3[3];
};
static_assert(sizeof(LiveGlowCB) == 96, "LiveGlowCB must be 96 bytes");

constexpr float kInputPillW = 428.0f;
constexpr float kInputLivePillW = 300.0f;
constexpr float kInputPillH = 60.0f;
constexpr float kInputMaxPillH = 180.0f;
constexpr float kInputCornerR = 30.0f;

constexpr float kThinkingPillH = 52.0f;
constexpr float kThinkingCornerR = 26.0f;

constexpr float kResponsePillW = 480.0f;
constexpr float kResponseHoverBonusW = 0.0f;
constexpr float kResponseCornerR = 26.0f;
constexpr float kResponseTopPad = 20.0f;
constexpr float kResponseBottomPad = 18.0f;
constexpr float kResponseSidePad = 22.0f;
constexpr float kResponseMaxViewportH = 436.0f;
constexpr float kResponseMinViewportH = 42.0f;
constexpr float kFollowupPillW = 392.0f;
constexpr float kFollowupLivePillW = 266.0f;
constexpr float kFollowupBarH = 50.0f;
constexpr float kFollowupMaxPillH = 156.0f;
constexpr float kInternalPillSidePad = 14.0f;
constexpr float kInternalPillTopGap = 10.0f;
constexpr float kInternalPillBottomPad = 12.0f;
constexpr float kResponseRevealDurationSec = 0.56f;
constexpr float kAnchorTopFraction = 0.243f; // Upper-quarter anchor matching reference window top edge

inline float smoothstep01(float edge0, float edge1, float x) {
    float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Smooth curtain progression with a brief ~56ms cushion so the glass pill opens
// before the blurred wave glides top -> bottom across the open surface.
inline float evalRevealProgress(float rawT) {
    float u = std::clamp((rawT - 0.10f) / 0.90f, 0.0f, 1.0f);
    float s = u * u * (3.0f - 2.0f * u);
    return 0.50f * u + 0.50f * s;
}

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
    // (unless Screen-Capture / Recording Mode is explicitly enabled via --allow-capture / AIDEN_ALLOW_CAPTURE=1)
    SetWindowDisplayAffinity(m_hwnd, m_allowScreenCapture ? WDA_NONE : WDA_EXCLUDEFROMCAPTURE);

    if (!createDeviceAndShaders()) return false;
    if (!createTextFormats()) return false;

    POINT pt{};
    GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    updateMonitorGeometry(mon);

    if (!createSwapChainAndTargets(m_canvasPhysW, m_canvasPhysH)) return false;

    m_icons.init(m_d2dContext.Get());
    m_images.start(m_hwnd);

    m_pillW.snap(kInputPillW);
    m_pillH.snap(kInputPillH);
    m_cornerR.snap(kInputCornerR);
    m_opacity.snap(0.0f);
    m_thinkingBlend.snap(0.0f);
    m_responseFade.snap(0.0f);
    m_responseReveal = 1.0f;
    m_followupDeploy.snap(0.0f);
    m_liveBlend.snap(0.0f);
    m_liveMode = false;
    m_hoverLiveBtn = false;
    m_hoverBottomGlow = false;
    resetRespondingLiveSprings(false);

    rebuildInputLayout();
    rebuildThinkingLayout();
    return true;
}

void PillRenderer::setAllowScreenCapture(bool allow) {
    if (m_allowScreenCapture == allow) return;

    if (allow && m_hwnd && m_windowShown && m_backdropSharpTex) {
        // While still excluded from capture (WDA_EXCLUDEFROMCAPTURE), grab one clean
        // full-canvas desktop snapshot via GDI (instant real pixels, zero DXGI blank-frame risk)
        // so glass refraction stays crystal clear and artifact-free after switching to WDA_NONE.
        RECT captureRect = {
            m_canvasScreenLeft,
            m_canvasScreenTop,
            m_canvasScreenLeft + (int)m_canvasPhysW,
            m_canvasScreenTop + (int)m_canvasPhysH
        };
        if (m_capture.captureRegionViaGDI(m_d3dContext.Get(), m_monitor, captureRect, m_backdropSharpTex.Get())) {
            m_validCanvasRect = { 0, 0, (LONG)m_canvasPhysW, (LONG)m_canvasPhysH };
            m_blurredCanvasRect = {};
            m_outsideActiveStale = false;
            m_lastBackdropCaptureTime = m_elapsedTime;
        }
    }

    m_allowScreenCapture = allow;
    if (m_hwnd) {
        SetWindowDisplayAffinity(m_hwnd, allow ? WDA_NONE : WDA_EXCLUDEFROMCAPTURE);
    }
    m_backdropDirty = true;
    m_frameDirty = true;
}

void PillRenderer::shutdown() {
    m_capture.release();
    m_icons.clear();
    m_images.shutdown();

    m_inputLayout.Reset();
    m_thinkingLayout.Reset();
    m_prevThinkingLayout.Reset();
    m_responseDoc.clear();
    m_cards.clear();
    m_a2ui.clear();
    m_inputFormat.Reset();
    m_thinkingFormat.Reset();
    m_responseFormat.Reset();
    m_codeFormat.Reset();
    m_codeHeaderFormat.Reset();
    m_tableCellFormat.Reset();
    m_a2uiTitleFormat.Reset();
    m_a2uiBodyFormat.Reset();
    m_a2uiCaptionFormat.Reset();
    m_a2uiMetricFormat.Reset();
    m_heroTempFormat.Reset();
    m_dwriteFactory.Reset();

    m_brush.Reset();
    m_boldBrush.Reset();
    m_codeBrush.Reset();
    m_linkBrush.Reset();
    m_kwBrush.Reset();
    m_strBrush.Reset();
    m_numBrush.Reset();
    m_commentBrush.Reset();
    m_caretCoolGlowBrush.Reset();
    m_caretWarmGlowBrush.Reset();
    m_unitStarGeom.Reset();
    m_pillClipGeom.Reset();
    m_cachedClipLeft = m_cachedClipTop = m_cachedClipW = m_cachedClipH = m_cachedClipR = -1.0f;
    m_d2dTargetBitmap.Reset();
    m_d2dContext.Reset();
    m_d2dDevice.Reset();
    m_d2dFactory.Reset();

    m_dcompVisual.Reset();
    m_dcompTarget.Reset();
    m_dcompDevice.Reset();

    m_blurHalf = {};
    m_blurQuarter = {};
    m_blurEighth = {};
    m_blurOut = {};
    m_responseBlurOut = {};
    m_responseLayerBitmap.Reset();
    m_responseLayerSRV.Reset();
    m_responseLayerTex.Reset();
    m_backdropSharpSRV.Reset();
    m_backdropSharpTex.Reset();

    m_backbufferRTV.Reset();
    m_backbufferTex.Reset();
    m_responseLayerRTV.Reset();
    m_swapChain.Reset();
    m_cbLiveGlow.Reset();
    m_cbResponseComp.Reset();
    m_cbGlass.Reset();
    m_cbBlur.Reset();
    m_linearClampSampler.Reset();
    m_scissorRS.Reset();
    m_premulBlendState.Reset();
    m_psLiveGlow.Reset();
    m_psResponseComp.Reset();
    m_psLiquidGlass.Reset();
    m_psBackdropKawaseUp.Reset();
    m_psBackdropKawaseDown.Reset();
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

    ComPtr<ID3DBlob> vsBlob, psDownBlob, psUpBlob, psBkDownBlob, psBkUpBlob, psGlassBlob, psRespCompBlob, psLiveGlowBlob;
    if (!compileShader("VS_Fullscreen", "vs_5_0", vsBlob)) return false;
    if (!compileShader("PS_GaussianH", "ps_5_0", psDownBlob)) return false;
    if (!compileShader("PS_GaussianV", "ps_5_0", psUpBlob)) return false;
    if (!compileShader("PS_KawaseDown", "ps_5_0", psBkDownBlob)) return false;
    if (!compileShader("PS_KawaseUp", "ps_5_0", psBkUpBlob)) return false;
    if (!compileShader("PS_LiquidGlass", "ps_5_0", psGlassBlob)) return false;
    if (!compileShader("PS_ResponseComposite", "ps_5_0", psRespCompBlob)) return false;
    if (!compileShader("PS_GeminiLiveGlow", "ps_5_0", psLiveGlowBlob)) return false;

    if (FAILED(m_d3dDevice->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vsFullscreen))) return false;
    if (FAILED(m_d3dDevice->CreatePixelShader(psDownBlob->GetBufferPointer(), psDownBlob->GetBufferSize(), nullptr, &m_psKawaseDown))) return false;
    if (FAILED(m_d3dDevice->CreatePixelShader(psUpBlob->GetBufferPointer(), psUpBlob->GetBufferSize(), nullptr, &m_psKawaseUp))) return false;
    if (FAILED(m_d3dDevice->CreatePixelShader(psBkDownBlob->GetBufferPointer(), psBkDownBlob->GetBufferSize(), nullptr, &m_psBackdropKawaseDown))) return false;
    if (FAILED(m_d3dDevice->CreatePixelShader(psBkUpBlob->GetBufferPointer(), psBkUpBlob->GetBufferSize(), nullptr, &m_psBackdropKawaseUp))) return false;
    if (FAILED(m_d3dDevice->CreatePixelShader(psGlassBlob->GetBufferPointer(), psGlassBlob->GetBufferSize(), nullptr, &m_psLiquidGlass))) return false;
    if (FAILED(m_d3dDevice->CreatePixelShader(psRespCompBlob->GetBufferPointer(), psRespCompBlob->GetBufferSize(), nullptr, &m_psResponseComp))) return false;
    if (FAILED(m_d3dDevice->CreatePixelShader(psLiveGlowBlob->GetBufferPointer(), psLiveGlowBlob->GetBufferSize(), nullptr, &m_psLiveGlow))) return false;

    D3D11_BLEND_DESC blendDesc{};
    blendDesc.RenderTarget[0].BlendEnable = TRUE;
    blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(m_d3dDevice->CreateBlendState(&blendDesc, &m_premulBlendState))) return false;

    D3D11_RASTERIZER_DESC rsDesc{};
    rsDesc.FillMode = D3D11_FILL_SOLID;
    rsDesc.CullMode = D3D11_CULL_NONE;
    rsDesc.DepthClipEnable = TRUE;
    rsDesc.ScissorEnable = TRUE;
    if (FAILED(m_d3dDevice->CreateRasterizerState(&rsDesc, &m_scissorRS))) return false;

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

    cbDesc.ByteWidth = sizeof(ResponseCompCB);
    if (FAILED(m_d3dDevice->CreateBuffer(&cbDesc, nullptr, &m_cbResponseComp))) return false;

    cbDesc.ByteWidth = sizeof(LiveGlowCB);
    if (FAILED(m_d3dDevice->CreateBuffer(&cbDesc, nullptr, &m_cbLiveGlow))) return false;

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
    if (FAILED(m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(0.49f, 0.83f, 0.99f, 0.98f), &m_codeBrush))) return false;
    if (FAILED(m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(0.45f, 0.78f, 1.0f, 0.98f), &m_linkBrush))) return false;
    if (FAILED(m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(0.82f, 0.65f, 1.00f, 0.98f), &m_kwBrush))) return false;
    if (FAILED(m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(0.56f, 0.95f, 0.72f, 0.98f), &m_strBrush))) return false;
    if (FAILED(m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(1.00f, 0.78f, 0.52f, 0.98f), &m_numBrush))) return false;
    if (FAILED(m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(0.76f, 0.82f, 0.92f, 0.62f), &m_commentBrush))) return false;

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
            fontName, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 17.0f, L"en-us", &m_inputFormat))) {
        return false;
    }
    m_inputFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);
    m_inputFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    if (FAILED(m_dwriteFactory->CreateTextFormat(
            fontName, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 15.5f, L"en-us", &m_thinkingFormat))) {
        return false;
    }
    m_thinkingFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    m_thinkingFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    if (FAILED(m_dwriteFactory->CreateTextFormat(
            fontName, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 17.0f, L"en-us", &m_responseFormat))) {
        return false;
    }
    m_responseFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    m_responseFormat->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_PROPORTIONAL, 1.12f, 1.12f);

    if (FAILED(m_dwriteFactory->CreateTextFormat(
            m_monoFontFamily.c_str(), nullptr, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 14.0f, L"en-us", &m_codeFormat))) {
        return false;
    }
    m_codeFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);
    m_codeFormat->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_PROPORTIONAL, 1.16f, 1.16f);

    if (FAILED(m_dwriteFactory->CreateTextFormat(
            m_monoFontFamily.c_str(), nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 11.5f, L"en-us", &m_codeHeaderFormat))) {
        return false;
    }
    m_codeHeaderFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    m_codeHeaderFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    if (FAILED(m_dwriteFactory->CreateTextFormat(
            fontName, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"en-us", &m_tableCellFormat))) {
        return false;
    }
    m_tableCellFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    m_tableCellFormat->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_PROPORTIONAL, 1.12f, 1.12f);

    if (FAILED(m_dwriteFactory->CreateTextFormat(
            fontName, nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 17.5f, L"en-us", &m_a2uiTitleFormat))) {
        return false;
    }
    m_a2uiTitleFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);

    if (FAILED(m_dwriteFactory->CreateTextFormat(
            fontName, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 14.5f, L"en-us", &m_a2uiBodyFormat))) {
        return false;
    }
    m_a2uiBodyFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);

    if (FAILED(m_dwriteFactory->CreateTextFormat(
            fontName, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"en-us", &m_a2uiCaptionFormat))) {
        return false;
    }
    m_a2uiCaptionFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);

    if (FAILED(m_dwriteFactory->CreateTextFormat(
            fontName, nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 21.0f, L"en-us", &m_a2uiMetricFormat))) {
        return false;
    }
    m_a2uiMetricFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    if (FAILED(m_dwriteFactory->CreateTextFormat(
            fontName, nullptr, DWRITE_FONT_WEIGHT_LIGHT, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 52.0f, L"en-us", &m_heroTempFormat))) {
        return false;
    }
    m_heroTempFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    return true;
}

bool PillRenderer::createSwapChainAndTargets(UINT physW, UINT physH) {
    physW = std::max(64u, physW);
    physH = std::max(64u, physH);

    m_d2dContext->SetTarget(nullptr);
    m_d2dTargetBitmap.Reset();
    m_backbufferRTV.Reset();
    m_backbufferTex.Reset();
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

    if (FAILED(m_swapChain->GetBuffer(0, IID_PPV_ARGS(&m_backbufferTex)))) return false;
    if (FAILED(m_d3dDevice->CreateRenderTargetView(m_backbufferTex.Get(), nullptr, &m_backbufferRTV))) return false;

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
    m_blurEighth = {};
    m_blurOut = {};
    m_responseBlurOut = {};
    m_blurHalf.width = std::max(1u, physW / 2);
    m_blurHalf.height = std::max(1u, physH / 2);
    m_blurQuarter.width = std::max(1u, physW / 4);
    m_blurQuarter.height = std::max(1u, physH / 4);
    m_blurEighth.width = std::max(1u, physW / 8);
    m_blurEighth.height = std::max(1u, physH / 8);
    m_blurOut.width = std::max(1u, physW / 2);
    m_blurOut.height = std::max(1u, physH / 2);
    m_responseBlurOut.width = std::max(1u, physW / 2);
    m_responseBlurOut.height = std::max(1u, physH / 2);

    if (!createBlurTarget(m_d3dDevice.Get(), m_blurHalf.width, m_blurHalf.height, m_blurHalf.tex, m_blurHalf.rtv, m_blurHalf.srv)) return false;
    if (!createBlurTarget(m_d3dDevice.Get(), m_blurQuarter.width, m_blurQuarter.height, m_blurQuarter.tex, m_blurQuarter.rtv, m_blurQuarter.srv)) return false;
    if (!createBlurTarget(m_d3dDevice.Get(), m_blurEighth.width, m_blurEighth.height, m_blurEighth.tex, m_blurEighth.rtv, m_blurEighth.srv)) return false;
    if (!createBlurTarget(m_d3dDevice.Get(), m_blurOut.width, m_blurOut.height, m_blurOut.tex, m_blurOut.rtv, m_blurOut.srv)) return false;
    if (!createBlurTarget(m_d3dDevice.Get(), m_responseBlurOut.width, m_responseBlurOut.height, m_responseBlurOut.tex, m_responseBlurOut.rtv, m_responseBlurOut.srv)) return false;

    // Offscreen response text layer (for subtle top/bottom edge blur & blurring behind floating glass pill)
    m_responseLayerBitmap.Reset();
    m_responseLayerRTV.Reset();
    m_responseLayerSRV.Reset();
    m_responseLayerTex.Reset();
    D3D11_TEXTURE2D_DESC respDesc{};
    respDesc.Width = physW;
    respDesc.Height = physH;
    respDesc.MipLevels = 1;
    respDesc.ArraySize = 1;
    respDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    respDesc.SampleDesc.Count = 1;
    respDesc.Usage = D3D11_USAGE_DEFAULT;
    respDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_d3dDevice->CreateTexture2D(&respDesc, nullptr, &m_responseLayerTex))) return false;
    if (FAILED(m_d3dDevice->CreateRenderTargetView(m_responseLayerTex.Get(), nullptr, &m_responseLayerRTV))) return false;
    if (FAILED(m_d3dDevice->CreateShaderResourceView(m_responseLayerTex.Get(), nullptr, &m_responseLayerSRV))) return false;
    ComPtr<IDXGISurface> respSurface;
    if (FAILED(m_responseLayerTex.As(&respSurface))) return false;
    if (FAILED(m_d2dContext->CreateBitmapFromDxgiSurface(respSurface.Get(), &bmpProps, &m_responseLayerBitmap))) return false;

    m_backdropDirty = true;
    m_validCanvasRect = {};
    m_blurredCanvasRect = {};
    m_outsideActiveStale = false;
    m_responseLayerDirty = true;
    return true;
}

void PillRenderer::updateMonitorGeometry(HMONITOR monitor) {
    if (!monitor) {
        POINT pt{};
        GetCursorPos(&pt);
        monitor = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    }

    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(monitor, &mi)) {
        RECT full = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
        mi.rcMonitor = full;
        mi.rcWork = full;
        m_monitorRefreshHz = 60;
    } else {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency >= 30) {
            m_monitorRefreshHz = dm.dmDisplayFrequency;
        } else {
            m_monitorRefreshHz = 60;
        }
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

    // Anchor the pill's top edge at ~24.3% of monitor height (horizontally centered)
    int fullW = m_monitorFullRect.right - m_monitorFullRect.left;
    int fullH = m_monitorFullRect.bottom - m_monitorFullRect.top;
    int centerX = m_monitorFullRect.left + fullW / 2;

    int pillTopPx = m_monitorFullRect.top + (int)std::round((float)fullH * kAnchorTopFraction);
    int idealTop = pillTopPx - (int)std::round(kShadowPadLogical * m_dpiScale);
    int maxPillPhysH = (int)std::ceil(
        (kResponseTopPad + kResponseMaxViewportH + kResponseBottomPad + kShadowPadLogical * 2.0f) * m_dpiScale
    );
    int maxTop = m_monitorWorkArea.bottom - maxPillPhysH - (int)(12.0f * m_dpiScale);
    if (maxTop > m_monitorWorkArea.top) {
        idealTop = std::clamp(idealTop, (int)m_monitorWorkArea.top, maxTop);
    }

    int nextLeft = centerX - (int)(m_canvasPhysW / 2);
    if (nextLeft != m_canvasScreenLeft || idealTop != m_canvasScreenTop) {
        m_positionDirty = true;
    }
    m_canvasScreenLeft = nextLeft;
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

float PillRenderer::computeInputBoxWidth() const {
    float baseW = (m_phase == PillPhase::Responding)
        ? std::min(kFollowupPillW, kResponsePillW - kInternalPillSidePad * 2.0f)
        : kInputPillW;
    return std::max(80.0f, baseW - 92.0f);
}

float PillRenderer::targetInputPillH() const {
    if (m_liveMode || m_inputText.empty()) return kInputPillH;
    return std::clamp(std::ceil(m_inputContentH) + 36.0f, kInputPillH, kInputMaxPillH);
}

float PillRenderer::targetFollowupPillH() const {
    if (m_liveMode || m_inputText.empty()) return kFollowupBarH;
    return std::clamp(std::ceil(m_inputContentH) + 28.0f, kFollowupBarH, kFollowupMaxPillH);
}

PillRenderer::FollowupGeom PillRenderer::computeFollowupGeom(float pillW, float pillH) const {
    FollowupGeom g;
    if (m_phase != PillPhase::Responding) return g;

    float pillTop = kShadowPadLogical + std::max(0.0f, (kInputPillH - pillH) * 0.5f);
    float viewportTop = pillTop + kResponseTopPad;

    float barW = std::min(kFollowupPillW, std::max(120.0f, pillW - kResponseSidePad * 2.0f));
    float barH = targetFollowupPillH();
    float barTop = viewportTop - m_responseScrollY + followupSectionOffsetY();

    g.active = true;
    g.width = barW;
    g.height = barH;
    g.cornerR = std::min(barH * 0.5f, 25.0f);
    g.centerX = kCanvasLogicalW * 0.5f;
    g.centerY = barTop + barH * 0.5f;
    g.opacity = 1.0f;
    g.uiAlpha = 1.0f;
    g.bottomWarp = 0.0f;
    return g;
}

void PillRenderer::wakeToInput(HMONITOR targetMonitor, bool connectedToBackend) {
    m_backendConnected = connectedToBackend;
    updateMonitorGeometry(targetMonitor);

    m_softHidden = false;
    m_standbyPhase = PillPhase::Input;
    m_phase = PillPhase::Input;
    m_liquidSquashHide = false;
    m_liquidSquashRestore = false;
    m_hideTransitionTime = 0.0f;
    m_inputText.clear();
    m_caretPos = 0;
    m_selectAll = false;
    m_inputScrollY = 0.0f;
    m_inputContentH = 24.0f;
    m_caretBlinkTime = 0.0f;
    m_hoverFollowupZone = false;
    m_hoverLiveBtn = false;
    m_hoverBottomGlow = false;
    m_liveMode = false;
    m_liveBlend.snap(0.0f);
    resetRespondingLiveSprings(false);
    m_followupTypingOpen = false;
    m_followupDeploy.snap(0.0f);
    m_responseRawW.clear();
    m_responseDoc.clear();
    m_cards.clear();
    m_a2ui.clear();
    resetResponseScroll();
    m_isStreaming = false;
    m_polishingResponse = false;
    m_responseReadyToReveal = false;
    m_responseDocDirty = false;
    m_polishRotateTimer = 0.0f;
    m_codeCopiedUntilTime = -1.0f;
    m_frameDirty = true;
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

    // Prime one real desktop capture frame of the anchored HUD canvas before revealing.
    // In Recording Mode (WDA_NONE), use instant GDI snapshot before ShowWindow (guaranteed real
    // pixels, zero DXGI blank-first-frame, zero OBS duplication contention) and skip if already shown.
    if (!m_allowScreenCapture || !m_windowShown || !m_capture.hasValidFrame()) {
        RECT captureRect = {
            m_canvasScreenLeft,
            m_canvasScreenTop,
            m_canvasScreenLeft + (int)m_canvasPhysW,
            m_canvasScreenTop + (int)m_canvasPhysH
        };
        bool updated = false;
        bool outsideDirty = false;
        if (m_allowScreenCapture) {
            updated = m_capture.captureRegionViaGDI(
                m_d3dContext.Get(), m_monitor, captureRect, m_backdropSharpTex.Get()
            );
        } else {
            m_capture.captureRegion(
                m_d3dDevice.Get(), m_d3dContext.Get(), m_monitor,
                captureRect, captureRect, m_backdropSharpTex.Get(), 32, true, updated, outsideDirty
            );
        }
        if (updated) {
            m_validCanvasRect = { 0, 0, (LONG)m_canvasPhysW, (LONG)m_canvasPhysH };
            m_blurredCanvasRect = {};
            m_outsideActiveStale = false;
            m_backdropDirty = true;
            m_lastBackdropCaptureTime = m_elapsedTime;
        }
    }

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

    m_pillW.velocity = 2200.0f;
    m_pillH.velocity = 160.0f;
    m_pillW.target = kInputPillW;
    m_pillH.target = kInputPillH;
    m_cornerR.target = kInputCornerR;
    m_opacity.target = 1.0f;
    m_thinkingBlend.target = 0.0f;
    m_responseFade.target = 0.0f;

    SetForegroundWindow(m_hwnd);
    SetFocus(m_hwnd);
    QueryPerformanceCounter(&m_lastFrameQpc);
}

void PillRenderer::softHideAnimated() {
    if (m_phase == PillPhase::Hidden) return;
    if (GetCapture() == m_hwnd) ReleaseCapture();

    // Preserve active Thinking / Responding / Input state for silent background completion
    // (Always exit Live voice mode on Esc so mic/speaker session is terminated cleanly)
    m_liveMode = false;
    m_liveBlend.snap(0.0f);
    m_hoverLiveBtn = false;
    bool wasResponding = (m_phase == PillPhase::Responding);
    m_standbyPhase = m_phase;
    m_softHidden = true;
    m_phase = PillPhase::Hidden;

    if (wasResponding) {
        // Liquid Squash dismiss: brief horizontal puff -> supple capsule tuck (zero beach-ball pop!)
        m_liquidSquashHide = true;
        m_liquidSquashRestore = false;
        m_hideTransitionTime = 0.0f;
        m_pillW.velocity = 720.0f;
        m_pillH.velocity = -520.0f;
        m_pillW.target = kResponsePillW * 0.82f;
        m_pillH.target = std::max(kInputPillH + 16.0f, m_pillH.value * 0.44f);
        m_cornerR.target = 40.0f;
        m_opacity.target = 1.0f; // Brief 75ms hold before dissolve so the squash reads clearly
        m_responseFade.target = 1.0f;
    } else {
        m_liquidSquashHide = false;
        m_liquidSquashRestore = false;
        m_opacity.target = 0.0f;
        m_pillW.target = 36.0f;
        m_pillH.target = 36.0f;
        m_cornerR.target = 18.0f;
        m_responseFade.target = 0.0f;
    }
    m_thinkingBlend.target = 0.0f;
    m_followupDeploy.target = 0.0f;
    m_hoverFollowupZone = false;
    m_followupTypingOpen = false;
    m_frameDirty = true;
}

void PillRenderer::restoreFromSoftHide(HMONITOR targetMonitor, bool connectedToBackend) {
    m_backendConnected = connectedToBackend;
    updateMonitorGeometry(targetMonitor);

    PillPhase targetPhase = m_standbyPhase;
    m_softHidden = false;

    if (targetPhase == PillPhase::Hidden) {
        targetPhase = PillPhase::Input;
    }
    m_phase = targetPhase;
    m_hoverFollowupZone = false;
    m_followupTypingOpen = false;
    m_followupDeploy.snap(0.0f);

    bool freshShow = !m_windowShown;
    if (freshShow) {
        m_pillW.snap(120.0f);
        m_pillH.snap(48.0f);
        m_cornerR.snap(24.0f);
        m_opacity.snap(0.0f);
        m_prevRenderedPillW = 120.0f;
        m_prevRenderedPillH = 48.0f;
    }

    if (!m_allowScreenCapture || !m_windowShown || !m_capture.hasValidFrame()) {
        RECT captureRect = {
            m_canvasScreenLeft,
            m_canvasScreenTop,
            m_canvasScreenLeft + (int)m_canvasPhysW,
            m_canvasScreenTop + (int)m_canvasPhysH
        };
        bool updated = false;
        bool outsideDirty = false;
        if (m_allowScreenCapture) {
            updated = m_capture.captureRegionViaGDI(
                m_d3dContext.Get(), m_monitor, captureRect, m_backdropSharpTex.Get()
            );
        } else {
            m_capture.captureRegion(
                m_d3dDevice.Get(), m_d3dContext.Get(), m_monitor,
                captureRect, captureRect, m_backdropSharpTex.Get(), 32, true, updated, outsideDirty
            );
        }
        if (updated) {
            m_validCanvasRect = { 0, 0, (LONG)m_canvasPhysW, (LONG)m_canvasPhysH };
            m_blurredCanvasRect = {};
            m_outsideActiveStale = false;
            m_backdropDirty = true;
            m_lastBackdropCaptureTime = m_elapsedTime;
        }
    }

    updateWindowPlacement(m_pillW.value, m_pillH.value);
    if (!m_windowShown) {
        if (m_backbufferRTV && m_swapChain) {
            float clearCol[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            m_d3dContext->ClearRenderTargetView(m_backbufferRTV.Get(), clearCol);
            m_swapChain->Present(0, 0);
        }
        ShowWindow(m_hwnd, SW_SHOW);
        m_windowShown = true;
    }

    if (m_phase == PillPhase::Thinking) {
        rebuildThinkingLayout();
        float targetW = std::clamp(m_thinkingMeasuredW + 84.0f, 186.0f, 444.0f);
        m_pillW.target = targetW;
        m_pillH.target = kThinkingPillH;
        m_cornerR.target = kThinkingCornerR;
        m_opacity.target = 1.0f;
        m_thinkingBlend.target = 1.0f;
        m_responseFade.target = 0.0f;
    } else if (m_phase == PillPhase::Responding) {
        if (m_responseDocDirty) {
            rebuildResponseLayout();
        }
        updateResponseMetrics();
        float viewportH = std::clamp(totalResponseDocH(), kResponseMinViewportH, kResponseMaxViewportH);
        float targetH = kResponseTopPad + viewportH + kResponseBottomPad;
        m_liquidSquashHide = false;
        m_liquidSquashRestore = true;
        if (freshShow) {
            m_pillW.snap(kResponsePillW * 0.80f);
            m_pillH.snap(std::max(kInputPillH + 16.0f, targetH * 0.42f));
            m_cornerR.snap(40.0f);
            m_opacity.snap(0.0f);
            m_responseFade.snap(0.88f);
            m_prevRenderedPillW = m_pillW.value;
            m_prevRenderedPillH = m_pillH.value;
        }
        m_pillW.velocity = 1040.0f;
        m_pillH.velocity = 760.0f;
        m_pillW.target = kResponsePillW;
        m_pillH.target = targetH;
        m_cornerR.target = kResponseCornerR;
        m_opacity.target = 1.0f;
        m_thinkingBlend.target = 0.0f;
        m_responseFade.target = 1.0f;
    } else {
        m_liquidSquashHide = false;
        m_liquidSquashRestore = false;
        rebuildInputLayout();
        m_pillW.target = kInputPillW;
        m_pillH.target = targetInputPillH();
        m_cornerR.target = kInputCornerR;
        m_opacity.target = 1.0f;
        m_thinkingBlend.target = 0.0f;
        m_responseFade.target = 0.0f;
    }

    SetForegroundWindow(m_hwnd);
    SetFocus(m_hwnd);
    m_frameDirty = true;
    QueryPerformanceCounter(&m_lastFrameQpc);
}

void PillRenderer::hideAnimated() {
    m_softHidden = false;
    m_standbyPhase = PillPhase::Input;
    if (m_phase == PillPhase::Hidden && !m_windowShown) {
        return;
    }
    if (GetCapture() == m_hwnd) ReleaseCapture();
    m_polishingResponse = false;
    m_responseReadyToReveal = false;
    m_polishRotateTimer = 0.0f;
    bool wasResponding = (m_phase == PillPhase::Responding);
    m_phase = PillPhase::Hidden;
    if (wasResponding) {
        m_liquidSquashHide = true;
        m_liquidSquashRestore = false;
        m_hideTransitionTime = 0.0f;
        m_pillW.velocity = 720.0f;
        m_pillH.velocity = -520.0f;
        m_pillW.target = kResponsePillW * 0.82f;
        m_pillH.target = std::max(kInputPillH + 16.0f, m_pillH.value * 0.44f);
        m_cornerR.target = 40.0f;
        m_opacity.target = 1.0f;
        m_responseFade.target = 1.0f;
    } else {
        m_liquidSquashHide = false;
        m_liquidSquashRestore = false;
        m_opacity.target = 0.0f;
        m_pillW.target = 36.0f;
        m_pillH.target = 36.0f;
        m_cornerR.target = 18.0f;
        m_responseFade.target = 0.0f;
    }
    m_thinkingBlend.target = 0.0f;
    m_followupDeploy.target = 0.0f;
    m_liveMode = false;
    m_liveBlend.target = 0.0f;
    m_hoverLiveBtn = false;
    m_hoverFollowupZone = false;
    m_followupTypingOpen = false;
    m_agyWork = {};
    m_agyWarm = {};
    m_frameDirty = true;
}

void PillRenderer::hidePillWindow() {
    m_opacity.snap(0.0f);
    m_thinkingBlend.snap(0.0f);
    m_responseFade.snap(0.0f);
    m_responseReveal = 1.0f;
    m_followupDeploy.snap(0.0f);
    m_liveBlend.snap(0.0f);
    m_liveMode = false;
    m_hoverLiveBtn = false;
    m_hoverBottomGlow = false;
    m_hoverFollowupZone = false;
    m_followupTypingOpen = false;
    m_liquidSquashHide = false;
    m_liquidSquashRestore = false;
    m_hideTransitionTime = 0.0f;
    resetRespondingLiveSprings(false);
    if (m_windowShown) {
        ShowWindow(m_hwnd, SW_HIDE);
        m_windowShown = false;
    }
    m_lastWinW = 0;
    m_lastWinH = 0;
    m_backdropBurstUntil = -1.0f;
    m_validCanvasRect = {};
    m_blurredCanvasRect = {};
    m_outsideActiveStale = false;
}

void PillRenderer::hideImmediate() {
    m_softHidden = false;
    m_standbyPhase = PillPhase::Input;
    m_polishingResponse = false;
    m_responseReadyToReveal = false;
    m_polishRotateTimer = 0.0f;
    m_phase = PillPhase::Hidden;
    hidePillWindow();
    m_capture.release();
}

void PillRenderer::enterThinking(const std::string& tag, const std::string& connector) {
    m_phase = PillPhase::Thinking;
    m_liquidSquashHide = false;
    m_liquidSquashRestore = false;
    m_inputText.clear();
    m_caretPos = 0;
    m_selectAll = false;
    m_inputScrollY = 0.0f;
    m_inputContentH = 24.0f;
    m_hoverFollowupZone = false;
    m_hoverLiveBtn = false;
    // Keep m_liveMode & m_liveBlend intact across Thinking -> Responding so delegated Live tasks
    // keep the voice session active and land in expanded Listening mode with cards visible.
    m_followupTypingOpen = false;
    m_followupDeploy.snap(0.0f);
    m_responseRawW.clear();
    m_responseDoc.clear();
    m_cards.clear();
    m_a2ui.clear();
    bool keepAgyCard = m_agyWork.active && (
        m_agyWork.status == "running" ||
        connector == "antigravity_work" ||
        tag.find("Antigravity") != std::string::npos ||
        tag.find("antigravity") != std::string::npos
    );
    if (!keepAgyCard) {
        m_agyWork = {};
    }
    resetResponseScroll();
    m_isStreaming = false;
    m_polishingResponse = false;
    m_responseReadyToReveal = false;
    m_responseDocDirty = false;
    m_polishRotateTimer = 0.0f;
    m_codeCopiedUntilTime = -1.0f;
    m_frameDirty = true;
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
    if (m_phase == PillPhase::Hidden) {
        if (!m_softHidden) return;
        // Silently track background task status while soft-hidden
        if (m_standbyPhase != PillPhase::Thinking) {
            m_standbyPhase = PillPhase::Thinking;
            m_responseRawW.clear();
            m_responseDoc.clear();
            m_cards.clear();
            m_a2ui.clear();
            m_responseScrollY = 0.0f;
            m_responseTargetScrollY = 0.0f;
            m_isStreaming = false;
            m_polishingResponse = false;
            m_responseReadyToReveal = false;
        }
        m_statusTagUtf8 = tag.empty() ? "Thinking" : tag;
        m_statusTextW = formatStatusLabel(utf8_to_wide(m_statusTagUtf8));
        m_statusFade = 1.0f;
        m_prevThinkingLayout.Reset();
        if (!connector.empty()) m_activeConnector = connector;
        rebuildThinkingLayout();
        return;
    }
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
    m_frameDirty = true;
}

std::string PillRenderer::pickNextPolishTag() {
    static const char* kPolishTags[] = {
        "Finishing up",
        "Pinpointing details",
        "Last-minute touches",
        "Polishing answer",
        "Synthesizing details",
        "Putting it together",
        "Wrapping up",
        "Dotting the i's",
        "Structuring response",
        "Gathering insights",
        "Almost ready",
    };
    constexpr int kCount = (int)(sizeof(kPolishTags) / sizeof(kPolishTags[0]));
    int idx = std::rand() % kCount;
    if (kCount > 1 && idx == m_lastPolishIdx) {
        idx = (idx + 1 + (std::rand() % (kCount - 1))) % kCount;
    }
    m_lastPolishIdx = idx;
    return kPolishTags[idx];
}

void PillRenderer::revealBufferedResponse() {
    if (m_phase == PillPhase::Hidden) return;
    m_polishingResponse = false;
    m_responseReadyToReveal = false;
    m_polishRotateTimer = 0.0f;
    m_isStreaming = false;

    m_phase = PillPhase::Responding;
    m_thinkingBlend.target = 0.0f;
    m_responseFade.snap(1.0f);
    m_responseReveal = 0.0f;
    m_hoverFollowupZone = false;
    m_hoverBottomGlow = false;
    m_followupTypingOpen = false;
    m_followupDeploy.snap(0.0f);
    resetRespondingLiveSprings(m_liveMode);
    if (m_liveMode) {
        // Bloom full-bottom horizon glow smoothly as the delegated Live response opens
        m_respGlowSpread.snap(0.18f);
        m_respGlowSpread.target = 1.0f;
        m_respGlowHeight.snap(0.25f);
        m_respGlowHeight.velocity = 3.6f;
        m_respGlowHeight.target = 1.0f;
    }

    if (m_responseDocDirty) {
        rebuildResponseLayout();
    }
    updateResponseMetrics();
    float viewportH = std::clamp(totalResponseDocH(), kResponseMinViewportH, kResponseMaxViewportH);
    m_pillW.target = kResponsePillW;
    m_pillH.target = kResponseTopPad + viewportH + kResponseBottomPad;
    m_cornerR.target = kResponseCornerR;
    m_frameDirty = true;
}

void PillRenderer::beginResponseStream() {
    if (m_phase == PillPhase::Hidden) {
        if (!m_softHidden) return;
        if (m_polishingResponse) {
            m_isStreaming = true;
            m_responseReadyToReveal = false;
            return;
        }
        std::string polishTag = pickNextPolishTag();
        m_standbyPhase = PillPhase::Thinking;
        m_activeConnector.clear();
        m_statusTagUtf8 = polishTag;
        m_statusTextW = formatStatusLabel(utf8_to_wide(polishTag));
        m_statusFade = 1.0f;
        m_prevThinkingLayout.Reset();
        rebuildThinkingLayout();
        m_isStreaming = true;
        m_polishingResponse = true;
        m_responseReadyToReveal = false;
        m_responseScrollY = 0.0f;
        m_responseTargetScrollY = 0.0f;
        return;
    }
    // If polishing cycles already began (e.g. during A2UI card generation), keep rotating seamlessly
    if (m_phase == PillPhase::Thinking && m_polishingResponse) {
        m_isStreaming = true;
        m_responseReadyToReveal = false;
        return;
    }
    std::string polishTag = pickNextPolishTag();
    if (m_phase != PillPhase::Thinking) {
        enterThinking(polishTag, "");
    } else {
        m_activeConnector.clear();
        updateStatusTag(polishTag, "");
    }

    m_isStreaming = true;
    m_polishingResponse = true;
    m_responseReadyToReveal = false;
    m_polishStartTime = m_elapsedTime;
    m_polishRotateTimer = 0.0f;
    resetResponseScroll();
}

void PillRenderer::updateResponseText(const std::string& utf8Markdown, bool isFinal) {
    if (m_phase == PillPhase::Hidden) {
        if (!m_softHidden) return;
        m_responseRawW = utf8_to_wide(utf8Markdown);
        m_responseDocDirty = true;
        m_isStreaming = !isFinal;
        if (isFinal) {
            rebuildResponseLayout();
            m_standbyPhase = PillPhase::Responding;
            m_polishingResponse = false;
            m_responseReadyToReveal = false;
        }
        return;
    }

    m_responseRawW = utf8_to_wide(utf8Markdown);
    m_responseDocDirty = true;
    m_isStreaming = !isFinal;

    if (m_phase == PillPhase::Responding) {
        rebuildResponseLayout();
        float viewportH = std::clamp(totalResponseDocH(), kResponseMinViewportH, kResponseMaxViewportH);
        m_pillW.target = kResponsePillW;
        m_pillH.target = kResponseTopPad + viewportH + kResponseBottomPad;
        m_cornerR.target = kResponseCornerR;
        m_thinkingBlend.target = 0.0f;
        m_responseFade.target = 1.0f;
        return;
    }

    if (!m_polishingResponse) {
        if (isFinal) {
            rebuildResponseLayout();
            revealBufferedResponse();
        } else {
            beginResponseStream();
        }
        return;
    }

    // While polishing (pill still showing Thinking shimmer), defer expensive Markdown + DirectWrite
    // layout rebuilds until the final text arrives so streaming chunks cost near-zero UI CPU.
    if (isFinal) {
        rebuildResponseLayout();
        m_responseReadyToReveal = true;
        m_streamEndTime = m_elapsedTime;
    }
}

void PillRenderer::showErrorText(const std::string& utf8Error) {
    if (m_phase == PillPhase::Hidden && !m_softHidden) return;
    updateResponseText(utf8Error, true);
}

void PillRenderer::setBackendConnected(bool connected) {
    m_backendConnected = connected;
}

MarkdownResources PillRenderer::makeMarkdownResources() const {
    MarkdownResources r;
    r.dwriteFactory = m_dwriteFactory.Get();
    r.bodyFormat = m_responseFormat.Get();
    r.codeFormat = m_codeFormat.Get();
    r.codeHeaderFormat = m_codeHeaderFormat.Get();
    r.tableCellFormat = m_tableCellFormat.Get();
    r.fillBrush = m_brush.Get();
    r.boldBrush = m_boldBrush.Get();
    r.codeBrush = m_codeBrush.Get();
    r.linkBrush = m_linkBrush.Get();
    r.kwBrush = m_kwBrush.Get();
    r.strBrush = m_strBrush.Get();
    r.numBrush = m_numBrush.Get();
    r.commentBrush = m_commentBrush.Get();
    r.uiFontFamily = m_uiFontFamily;
    r.monoFontFamily = m_monoFontFamily;
    return r;
}

A2UIResources PillRenderer::makeA2uiResources() const {
    A2UIResources r;
    r.dwriteFactory = m_dwriteFactory.Get();
    r.brush = m_brush.Get();
    r.titleFormat = m_a2uiTitleFormat.Get();
    r.bodyFormat = m_a2uiBodyFormat.Get();
    r.captionFormat = m_a2uiCaptionFormat.Get();
    r.monoFormat = m_codeFormat.Get();
    r.metricFormat = m_a2uiMetricFormat.Get();
    return r;
}

CardRenderResources PillRenderer::makeCardResources() {
    CardRenderResources r;
    r.dwriteFactory = m_dwriteFactory.Get();
    r.brush = m_brush.Get();
    r.titleFormat = m_a2uiTitleFormat.Get();
    r.bodyFormat = m_a2uiBodyFormat.Get();
    r.captionFormat = m_a2uiCaptionFormat.Get();
    r.metricFormat = m_a2uiMetricFormat.Get();
    r.heroTempFormat = m_heroTempFormat.Get();
    r.imageCache = &m_images;
    r.iconCache = &m_icons;
    return r;
}

float PillRenderer::cardsSectionOffsetY() const {
    float mdH = m_responseDoc.empty() ? 0.0f : std::ceil(m_responseDoc.totalHeight());
    return (mdH > 0.5f) ? (mdH + 12.0f) : 0.0f;
}

float PillRenderer::a2uiSectionOffsetY() const {
    float cur = m_responseDoc.empty() ? 0.0f : std::ceil(m_responseDoc.totalHeight());
    float cardsH = m_cards.empty() ? 0.0f : std::ceil(m_cards.totalHeight());
    if (cardsH > 0.5f) {
        cur = (cur > 0.5f) ? (cur + 12.0f + cardsH) : cardsH;
    }
    return (cur > 0.5f) ? (cur + 12.0f) : 0.0f;
}

float PillRenderer::agyWorkSectionOffsetY() const {
    float cur = m_responseDoc.empty() ? 0.0f : std::ceil(m_responseDoc.totalHeight());
    float cardsH = m_cards.empty() ? 0.0f : std::ceil(m_cards.totalHeight());
    if (cardsH > 0.5f) {
        cur = (cur > 0.5f) ? (cur + 12.0f + cardsH) : cardsH;
    }
    float a2uiH = m_a2ui.empty() ? 0.0f : std::ceil(m_a2ui.totalHeight());
    if (a2uiH > 0.5f) {
        cur = (cur > 0.5f) ? (cur + 12.0f + a2uiH) : a2uiH;
    }
    return (cur > 0.5f) ? (cur + 12.0f) : 0.0f;
}

bool PillRenderer::shouldShowAgyWarmChip() const {
    if (!m_agyWarm.warm || m_liveMode) return false;
    if (m_agyWork.active && m_agyWork.status == "running") return false;
    return true;
}

float PillRenderer::agyWarmChipOffsetY() const {
    return m_responseContentH + 10.0f;
}

float PillRenderer::followupSectionOffsetY() const {
    return m_responseContentH + (shouldShowAgyWarmChip() ? 42.0f : 16.0f);
}

float PillRenderer::totalResponseDocH() const {
    if (m_liveMode) {
        // Tucks slightly tighter in Live mode while leaving a clean glowing clickable footer strip
        return m_responseContentH + 40.0f;
    }
    return followupSectionOffsetY() + targetFollowupPillH() + 4.0f;
}

void PillRenderer::scrollToFollowupBar() {
    if (m_phase != PillPhase::Responding) return;
    float totalH = totalResponseDocH();
    float viewportH = std::clamp(totalH, kResponseMinViewportH, kResponseMaxViewportH);
    m_responseTargetScrollY = std::max(0.0f, totalH - viewportH);
    m_scrollOverscroll.target = 0.0f;
}

void PillRenderer::resetResponseScroll() {
    m_responseBaseScrollY = 0.0f;
    m_responseScrollY = 0.0f;
    m_responseTargetScrollY = 0.0f;
    m_scrollOverscroll.snap(0.0f);
}

void PillRenderer::applyResponseScrollDelta(float step) {
    if (m_phase != PillPhase::Responding) return;
    float totalH = totalResponseDocH();
    float viewportH = std::clamp(totalH, kResponseMinViewportH, kResponseMaxViewportH);
    float maxScroll = std::max(0.0f, totalH - viewportH);

    // If currently rubber-banded past an edge and scrolling back toward bounds, unwind overscroll first
    if ((m_scrollOverscroll.value < -0.5f && step > 0.0f) ||
        (m_scrollOverscroll.value > 0.5f && step < 0.0f)) {
        float before = m_scrollOverscroll.value;
        float after = before + step * 0.65f;
        if ((before < 0.0f && after >= 0.0f) || (before > 0.0f && after <= 0.0f)) {
            m_scrollOverscroll.value = 0.0f;
            m_scrollOverscroll.velocity *= 0.25f;
        } else {
            m_scrollOverscroll.value = after;
            m_scrollOverscroll.velocity *= 0.5f;
            return;
        }
    }

    float rawNext = m_responseTargetScrollY + step;
    float clampedNext = std::clamp(rawNext, 0.0f, maxScroll);
    float overflow = rawNext - clampedNext;
    m_responseTargetScrollY = clampedNext;

    if (std::abs(overflow) > 0.01f) {
        constexpr float kMaxOverscroll = 54.0f;
        float cur = m_scrollOverscroll.value;
        float resist = 1.0f / (1.0f + std::abs(cur) / 26.0f);
        float impulse = overflow * resist;
        m_scrollOverscroll.velocity = std::clamp(m_scrollOverscroll.velocity + impulse * 6.5f, -720.0f, 720.0f);
        m_scrollOverscroll.value = std::clamp(cur + impulse * 0.28f, -kMaxOverscroll, kMaxOverscroll);
        m_scrollOverscroll.target = 0.0f;
    }
}

void PillRenderer::updateResponseMetrics() {
    float mdH = m_responseDoc.empty() ? 0.0f : std::ceil(m_responseDoc.totalHeight());
    float cardsH = m_cards.empty() ? 0.0f : std::ceil(m_cards.totalHeight());
    float a2uiH = m_a2ui.empty() ? 0.0f : std::ceil(m_a2ui.totalHeight());
    float agyH = (m_agyWork.active && m_agyWork.totalH > 0.5f) ? std::ceil(m_agyWork.totalH) : 0.0f;
    float combined = mdH;
    if (cardsH > 0.5f) {
        combined = (combined > 0.5f) ? (combined + 12.0f + cardsH) : cardsH;
    }
    if (a2uiH > 0.5f) {
        combined = (combined > 0.5f) ? (combined + 12.0f + a2uiH) : a2uiH;
    }
    if (agyH > 0.5f) {
        combined = (combined > 0.5f) ? (combined + 12.0f + agyH) : agyH;
    }
    m_responseContentH = std::max(kResponseMinViewportH, combined + 4.0f);
    m_responseLayerDirty = true;
    m_frameDirty = true;
}

void PillRenderer::addUiCard(const std::string& cardType, const std::string& utf8CardJson) {
    if ((m_phase == PillPhase::Hidden && !m_softHidden) || cardType.empty() || utf8CardJson.empty()) return;
    CardRenderResources cres = makeCardResources();
    if (m_cards.addCardJson(cardType, utf8CardJson, kResponsePillW - kResponseSidePad * 2.0f, cres)) {
        m_cards.prefetchImages(m_d2dContext.Get(), cres);
        updateResponseMetrics();
        if (m_phase == PillPhase::Hidden && m_softHidden) {
            m_standbyPhase = PillPhase::Responding;
            return;
        }
        if (m_phase == PillPhase::Responding) {
            float viewportH = std::clamp(totalResponseDocH(), kResponseMinViewportH, kResponseMaxViewportH);
            m_pillW.target = kResponsePillW;
            m_pillH.target = kResponseTopPad + viewportH + kResponseBottomPad;
            m_cornerR.target = kResponseCornerR;
            m_thinkingBlend.target = 0.0f;
            m_responseFade.target = 1.0f;
        } else {
            if (!m_polishingResponse) {
                beginResponseStream();
            }
            if (!m_responseReadyToReveal) {
                m_responseReadyToReveal = true;
                m_streamEndTime = m_elapsedTime;
            }
        }
    }
}

void PillRenderer::addA2uiSurface(const std::string& utf8SurfaceJson) {
    if ((m_phase == PillPhase::Hidden && !m_softHidden) || utf8SurfaceJson.empty()) return;
    float textBoxW = kResponsePillW - kResponseSidePad * 2.0f;
    if (m_a2ui.addSurfaceJson(utf8SurfaceJson, textBoxW, makeA2uiResources())) {
        updateResponseMetrics();
        if (m_phase == PillPhase::Hidden && m_softHidden) {
            m_standbyPhase = PillPhase::Responding;
            return;
        }
        if (m_phase == PillPhase::Responding) {
            float viewportH = std::clamp(totalResponseDocH(), kResponseMinViewportH, kResponseMaxViewportH);
            m_pillW.target = kResponsePillW;
            m_pillH.target = kResponseTopPad + viewportH + kResponseBottomPad;
            m_cornerR.target = kResponseCornerR;
            m_thinkingBlend.target = 0.0f;
            m_responseFade.target = 1.0f;
        } else {
            if (!m_polishingResponse) {
                beginResponseStream();
            }
            if (!m_responseReadyToReveal) {
                m_responseReadyToReveal = true;
                m_streamEndTime = m_elapsedTime;
            }
        }
    }
}

void PillRenderer::onAgyPlanEvent(const std::string& type, const std::string& rawJson) {
    if (type == "agy_plan_hide") {
        return;
    }
    mini_json::Value root;
    if (!mini_json::parse(rawJson, root) || !root.isObject()) return;

    std::string latestStep;
    const mini_json::Value* stepsVal = root.get("steps");
    if (stepsVal && stepsVal->isArray() && !stepsVal->arrVal.empty()) {
        for (auto it = stepsVal->arrVal.rbegin(); it != stepsVal->arrVal.rend(); ++it) {
            std::string txt = it->getString("text");
            if (!txt.empty()) {
                latestStep = txt;
                break;
            }
        }
    }
    if (latestStep.empty()) {
        latestStep = (root.getString("mode") == "revise")
            ? "Revising Antigravity plan"
            : "Inspecting with Antigravity";
    }
    if (latestStep.size() > 48) {
        latestStep = latestStep.substr(0, 45) + "...";
    }
    updateStatusTag(latestStep, "antigravity_work");
}

void PillRenderer::relayoutAgyWorkCard(float contentWidth) {
    if (!m_agyWork.active) {
        m_agyWork.totalH = 0.0f;
        return;
    }
    const float padX = 13.0f;
    const float headerH = 26.0f;
    const float stepTextW = std::max(120.0f, contentWidth - padX * 2.0f - 16.0f);

    float y = 11.0f + headerH;

    const size_t totalSteps = m_agyWork.steps.size();
    const size_t startIdx = (!m_agyWork.showAllSteps && totalSteps > 4) ? (totalSteps - 4) : 0;

    if (totalSteps > 0) {
        y += 9.0f;
        for (size_t i = startIdx; i < totalSteps; ++i) {
            float h = 17.0f;
            if (m_dwriteFactory && m_a2uiCaptionFormat && !m_agyWork.steps[i].text.empty()) {
                ComPtr<IDWriteTextLayout> tl;
                if (SUCCEEDED(m_dwriteFactory->CreateTextLayout(
                        m_agyWork.steps[i].text.c_str(),
                        (UINT32)m_agyWork.steps[i].text.size(),
                        m_a2uiCaptionFormat.Get(),
                        stepTextW,
                        60.0f,
                        &tl))) {
                    DWRITE_TEXT_METRICS tm{};
                    if (SUCCEEDED(tl->GetMetrics(&tm))) {
                        h = std::max(16.0f, std::ceil(tm.height) + 1.0f);
                    }
                }
            }
            m_agyWork.steps[i].measuredH = h;
            y += h + 4.0f;
        }
    }

    const bool isRunning = (m_agyWork.status == "running");
    const bool hasMoreSteps = totalSteps > 4;
    const bool hasSummary = !isRunning && !m_agyWork.summaryW.empty();

    m_agyWork.hasShowAllBtn = hasMoreSteps;
    m_agyWork.hasSummaryBtn = hasSummary;
    m_agyWork.hasStopBtn = isRunning;

    if (hasMoreSteps || hasSummary) {
        y += 6.0f;
        float btnX = padX;
        const float btnH = 22.0f;
        if (hasMoreSteps) {
            float btnW = m_agyWork.showAllSteps ? 80.0f : 92.0f;
            m_agyWork.showAllBtnRect = D2D1::RectF(btnX, y, btnX + btnW, y + btnH);
            btnX += btnW + 8.0f;
        }
        if (hasSummary) {
            float btnW = m_agyWork.showSummary ? 106.0f : 86.0f;
            m_agyWork.summaryBtnRect = D2D1::RectF(btnX, y, btnX + btnW, y + btnH);
        }
        y += btnH + 4.0f;
    }

    m_agyWork.summaryBoxH = 0.0f;
    if (hasSummary && m_agyWork.showSummary) {
        y += 5.0f;
        float sumW = std::max(120.0f, contentWidth - padX * 2.0f - 18.0f);
        float sh = 40.0f;
        if (m_dwriteFactory && m_a2uiCaptionFormat) {
            ComPtr<IDWriteTextLayout> tl;
            std::wstring clipped = m_agyWork.summaryW.size() > 900
                ? (m_agyWork.summaryW.substr(0, 897) + L"...")
                : m_agyWork.summaryW;
            if (SUCCEEDED(m_dwriteFactory->CreateTextLayout(
                    clipped.c_str(),
                    (UINT32)clipped.size(),
                    m_a2uiCaptionFormat.Get(),
                    sumW,
                    220.0f,
                    &tl))) {
                DWRITE_TEXT_METRICS tm{};
                if (SUCCEEDED(tl->GetMetrics(&tm))) {
                    sh = std::clamp(std::ceil(tm.height) + 16.0f, 34.0f, 180.0f);
                }
            }
        }
        m_agyWork.summaryBoxH = sh;
        y += sh + 2.0f;
    }

    if (isRunning) {
        float stopW = m_agyWork.stopping ? 66.0f : 56.0f;
        float stopR = contentWidth - padX;
        m_agyWork.stopBtnRect = D2D1::RectF(stopR - stopW, 12.0f, stopR, 34.0f);
    }

    m_agyWork.totalH = y + 10.0f;
}

void PillRenderer::onAgyWorkEvent(const std::string& type, const std::string& rawJson) {
    if (type == "agy_work_hide") {
        m_agyWork = {};
        updateResponseMetrics();
        if (m_phase == PillPhase::Responding) {
            float viewportH = std::clamp(totalResponseDocH(), kResponseMinViewportH, kResponseMaxViewportH);
            m_pillH.target = kResponseTopPad + viewportH + kResponseBottomPad;
        }
        return;
    }

    mini_json::Value root;
    if (!mini_json::parse(rawJson, root) || !root.isObject()) return;

    std::string jid = root.getString("job_id");
    bool isNewJob = (type == "agy_work_start") || (!jid.empty() && jid != m_agyWork.jobId);
    if (isNewJob) {
        m_agyWork = {};
        m_agyWork.active = true;
        m_agyWork.jobId = jid;
        m_agyWork.task = root.getString("task");
        m_agyWork.status = "running";
    } else if (!m_agyWork.active) {
        m_agyWork.active = true;
        if (!jid.empty()) m_agyWork.jobId = jid;
    }

    if (root.has("elapsed_sec")) {
        m_agyWork.elapsedSec = std::max(0, (int)root.getNumber("elapsed_sec", (double)m_agyWork.elapsedSec));
    }

    if (type == "agy_work_done") {
        std::string st = root.getString("status", "completed");
        m_agyWork.status = (st == "failed") ? "failed" : "completed";
        m_agyWork.stopping = false;
        std::string sum = root.getString("summary");
        if (!sum.empty()) {
            m_agyWork.summaryW = utf8_to_wide(sum);
        }
    }

    const mini_json::Value* stepsVal = root.get("steps");
    if (stepsVal && stepsVal->isArray()) {
        std::vector<AgyStepItem> parsed;
        parsed.reserve(stepsVal->arrVal.size());
        for (const auto& item : stepsVal->arrVal) {
            std::string txt = item.getString("text");
            if (txt.empty()) continue;
            AgyStepItem stItem;
            stItem.text = utf8_to_wide(txt);
            stItem.isActive = (m_agyWork.status == "running") && (item.getString("status") == "active");
            parsed.push_back(std::move(stItem));
        }
        if (!parsed.empty()) {
            m_agyWork.steps = std::move(parsed);
        }
    }

    relayoutAgyWorkCard(kResponsePillW - kResponseSidePad * 2.0f);
    updateResponseMetrics();

    if (m_phase == PillPhase::Responding) {
        float viewportH = std::clamp(totalResponseDocH(), kResponseMinViewportH, kResponseMaxViewportH);
        m_pillW.target = kResponsePillW;
        m_pillH.target = kResponseTopPad + viewportH + kResponseBottomPad;
        m_cornerR.target = kResponseCornerR;
    } else if (m_phase == PillPhase::Hidden && m_softHidden && type == "agy_work_done") {
        m_standbyPhase = PillPhase::Responding;
    }
}

void PillRenderer::onAgySessionWarm(const std::string& rawJson) {
    mini_json::Value root;
    if (!mini_json::parse(rawJson, root) || !root.isObject()) return;

    bool warm = root.getBool("warm", false);
    m_agyWarm.warm = warm;
    if (warm) {
        m_agyWarm.cwd = root.getString("cwd");
        std::string lbl = root.getString("label", "workspace");
        m_agyWarm.labelW = utf8_to_wide(lbl);
    } else {
        m_agyWarm.cwd.clear();
        m_agyWarm.labelW.clear();
        m_agyWarm.hoverCloseBtn = false;
        m_agyWarm.hasCloseBtn = false;
    }

    updateResponseMetrics();
    if (m_phase == PillPhase::Responding) {
        float viewportH = std::clamp(totalResponseDocH(), kResponseMinViewportH, kResponseMaxViewportH);
        m_pillH.target = kResponseTopPad + viewportH + kResponseBottomPad;
    }
}

void PillRenderer::drawAgyWorkCard(float originX, float originY, float width, float clipTop, float clipBot) {
    if (!m_agyWork.active || m_agyWork.totalH <= 0.5f) return;
    if (originY + m_agyWork.totalH < clipTop - 8.0f || originY > clipBot + 8.0f) return;
    if (!m_d2dContext || !m_brush || !m_dwriteFactory) return;

    const bool isRunning = (m_agyWork.status == "running");
    const bool isCompleted = (m_agyWork.status == "completed");
    const bool isFailed = (m_agyWork.status == "failed");

    D2D1_ROUNDED_RECT cardRR = D2D1::RoundedRect(
        D2D1::RectF(originX, originY, originX + width, originY + m_agyWork.totalH),
        15.0f, 15.0f
    );
    if (isCompleted) {
        m_brush->SetColor(D2D1::ColorF(0.06f, 0.72f, 0.50f, 0.075f));
        m_d2dContext->FillRoundedRectangle(cardRR, m_brush.Get());
        m_brush->SetColor(D2D1::ColorF(0.20f, 0.83f, 0.60f, 0.28f));
        m_d2dContext->DrawRoundedRectangle(cardRR, m_brush.Get(), 1.0f);
    } else if (isFailed) {
        m_brush->SetColor(D2D1::ColorF(0.94f, 0.27f, 0.27f, 0.075f));
        m_d2dContext->FillRoundedRectangle(cardRR, m_brush.Get());
        m_brush->SetColor(D2D1::ColorF(0.97f, 0.44f, 0.44f, 0.30f));
        m_d2dContext->DrawRoundedRectangle(cardRR, m_brush.Get(), 1.0f);
    } else {
        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.055f));
        m_d2dContext->FillRoundedRectangle(cardRR, m_brush.Get());
        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f));
        m_d2dContext->DrawRoundedRectangle(cardRR, m_brush.Get(), 1.0f);
    }

    const float padX = 13.0f;
    float hx = originX + padX;
    float hy = originY + 23.0f;

    ID2D1Bitmap* agyBmp = m_icons.resolveConnectorIcon("", "antigravity_work");
    if (agyBmp) {
        D2D1_RECT_F ir = D2D1::RectF(hx, hy - 8.0f, hx + 16.0f, hy + 8.0f);
        m_d2dContext->DrawBitmap(agyBmp, ir, 0.96f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        hx += 22.0f;
    }

    if (isCompleted) {
        m_brush->SetColor(D2D1::ColorF(0.20f, 0.83f, 0.60f, 0.96f));
        m_d2dContext->DrawLine(D2D1::Point2F(hx, hy), D2D1::Point2F(hx + 3.5f, hy + 3.5f), m_brush.Get(), 2.0f);
        m_d2dContext->DrawLine(D2D1::Point2F(hx + 3.5f, hy + 3.5f), D2D1::Point2F(hx + 9.5f, hy - 3.5f), m_brush.Get(), 2.0f);
        hx += 16.0f;
    } else if (isFailed) {
        m_brush->SetColor(D2D1::ColorF(0.97f, 0.44f, 0.44f, 0.95f));
        m_d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(hx + 4.0f, hy), 3.6f, 3.6f), m_brush.Get());
        hx += 14.0f;
    }

    std::wstring titleW = isRunning
        ? (m_agyWork.stopping ? L"Stopping..." : L"Antigravity Working")
        : (isCompleted ? L"Antigravity Completed" : L"Antigravity Stopped");
    if (m_a2uiBodyFormat) {
        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.93f));
        m_d2dContext->DrawTextW(
            titleW.c_str(), (UINT32)titleW.size(), m_a2uiBodyFormat.Get(),
            D2D1::RectF(hx, originY + 13.0f, originX + width - 118.0f, originY + 34.0f),
            m_brush.Get()
        );
    }

    int safeSec = std::max(0, m_agyWork.elapsedSec);
    wchar_t timerBuf[16];
    std::swprintf(timerBuf, 16, L"%02d:%02d", safeSec / 60, safeSec % 60);
    float timerRight = isRunning ? (originX + m_agyWork.stopBtnRect.left - 8.0f) : (originX + width - padX);
    if (m_codeFormat) {
        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.56f));
        m_d2dContext->DrawTextW(
            timerBuf, (UINT32)std::wcslen(timerBuf), m_codeFormat.Get(),
            D2D1::RectF(timerRight - 46.0f, originY + 15.0f, timerRight, originY + 33.0f),
            m_brush.Get()
        );
    }

    if (isRunning && m_agyWork.hasStopBtn) {
        D2D1_RECT_F sr = D2D1::RectF(
            originX + m_agyWork.stopBtnRect.left,
            originY + m_agyWork.stopBtnRect.top,
            originX + m_agyWork.stopBtnRect.right,
            originY + m_agyWork.stopBtnRect.bottom
        );
        D2D1_ROUNDED_RECT stopRR = D2D1::RoundedRect(sr, 11.0f, 11.0f);
        if (m_agyWork.hoverStopBtn) {
            m_brush->SetColor(D2D1::ColorF(0.94f, 0.27f, 0.27f, 0.24f));
            m_d2dContext->FillRoundedRectangle(stopRR, m_brush.Get());
            m_brush->SetColor(D2D1::ColorF(0.97f, 0.44f, 0.44f, 0.50f));
        } else {
            m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f));
            m_d2dContext->FillRoundedRectangle(stopRR, m_brush.Get());
            m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f));
        }
        m_d2dContext->DrawRoundedRectangle(stopRR, m_brush.Get(), 1.0f);
        m_brush->SetColor(m_agyWork.hoverStopBtn ? D2D1::ColorF(1.0f, 0.80f, 0.80f, 0.98f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.84f));
        m_d2dContext->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(sr.left + 8.0f, sr.top + 7.5f, sr.left + 14.5f, sr.top + 14.0f), 1.5f, 1.5f),
            m_brush.Get()
        );
        if (m_a2uiCaptionFormat) {
            std::wstring lbl = m_agyWork.stopping ? L"..." : L"Stop";
            m_d2dContext->DrawTextW(
                lbl.c_str(), (UINT32)lbl.size(), m_a2uiCaptionFormat.Get(),
                D2D1::RectF(sr.left + 18.0f, sr.top + 3.0f, sr.right - 4.0f, sr.bottom),
                m_brush.Get()
            );
        }
    }

    float curY = originY + 37.0f;
    const size_t totalSteps = m_agyWork.steps.size();
    const size_t startIdx = (!m_agyWork.showAllSteps && totalSteps > 4) ? (totalSteps - 4) : 0;
    const float stepTextW = std::max(120.0f, width - padX * 2.0f - 16.0f);

    if (totalSteps > 0) {
        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f));
        m_d2dContext->DrawLine(
            D2D1::Point2F(originX + padX, curY + 2.0f),
            D2D1::Point2F(originX + width - padX, curY + 2.0f),
            m_brush.Get(), 1.0f
        );
        curY += 9.0f;

        for (size_t i = startIdx; i < totalSteps; ++i) {
            const auto& st = m_agyWork.steps[i];
            bool isErrTail = isFailed && (i + 1 == totalSteps);
            float dotY = curY + 7.5f;
            if (st.isActive && isRunning) {
                // Static neutral grey dot for active/running step (no blinking)
                m_brush->SetColor(D2D1::ColorF(0.66f, 0.70f, 0.76f, 0.82f));
                m_d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(originX + padX + 3.0f, dotY), 2.5f, 2.5f), m_brush.Get());
            } else if (isErrTail) {
                m_brush->SetColor(D2D1::ColorF(0.97f, 0.44f, 0.44f, 0.92f));
                m_d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(originX + padX + 3.0f, dotY), 2.5f, 2.5f), m_brush.Get());
            } else {
                // Static emerald green dot once step is done
                m_brush->SetColor(D2D1::ColorF(0.20f, 0.83f, 0.60f, 0.78f));
                m_d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(originX + padX + 3.0f, dotY), 2.5f, 2.5f), m_brush.Get());
            }

            if (m_a2uiCaptionFormat) {
                if (isErrTail) {
                    m_brush->SetColor(D2D1::ColorF(0.99f, 0.65f, 0.65f, 0.94f));
                } else if (st.isActive && isRunning) {
                    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.94f));
                } else {
                    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.58f));
                }
                m_d2dContext->DrawTextW(
                    st.text.c_str(), (UINT32)st.text.size(), m_a2uiCaptionFormat.Get(),
                    D2D1::RectF(originX + padX + 13.0f, curY, originX + padX + 13.0f + stepTextW, curY + st.measuredH + 2.0f),
                    m_brush.Get()
                );
            }
            curY += st.measuredH + 4.0f;
        }
    }

    if (m_agyWork.hasShowAllBtn || m_agyWork.hasSummaryBtn) {
        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.07f));
        m_d2dContext->DrawLine(
            D2D1::Point2F(originX + padX, curY + 1.0f),
            D2D1::Point2F(originX + width - padX, curY + 1.0f),
            m_brush.Get(), 1.0f
        );

        auto drawPillToggle = [&](const D2D1_RECT_F& localR, const std::wstring& txt, bool hovered, bool active) {
            D2D1_RECT_F r = D2D1::RectF(originX + localR.left, originY + localR.top, originX + localR.right, originY + localR.bottom);
            D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, 11.0f, 11.0f);
            m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (hovered || active) ? 0.13f : 0.055f));
            m_d2dContext->FillRoundedRectangle(rr, m_brush.Get());
            m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (hovered || active) ? 0.25f : 0.12f));
            m_d2dContext->DrawRoundedRectangle(rr, m_brush.Get(), 1.0f);
            if (m_a2uiCaptionFormat) {
                m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (hovered || active) ? 0.95f : 0.74f));
                m_d2dContext->DrawTextW(
                    txt.c_str(), (UINT32)txt.size(), m_a2uiCaptionFormat.Get(),
                    D2D1::RectF(r.left + 9.0f, r.top + 3.0f, r.right - 6.0f, r.bottom),
                    m_brush.Get()
                );
            }
        };

        if (m_agyWork.hasShowAllBtn) {
            std::wstring lbl = m_agyWork.showAllSteps
                ? L"Show fewer"
                : (L"Show all (" + std::to_wstring(totalSteps) + L")");
            drawPillToggle(m_agyWork.showAllBtnRect, lbl, m_agyWork.hoverShowAllBtn, m_agyWork.showAllSteps);
        }
        if (m_agyWork.hasSummaryBtn) {
            std::wstring lbl = m_agyWork.showSummary ? L"Hide summary \u25B4" : L"Summary \u25BE";
            drawPillToggle(m_agyWork.summaryBtnRect, lbl, m_agyWork.hoverSummaryBtn, m_agyWork.showSummary);
        }
        curY += 32.0f;
    }

    if (m_agyWork.hasSummaryBtn && m_agyWork.showSummary && m_agyWork.summaryBoxH > 0.5f) {
        float boxTop = curY + 5.0f;
        D2D1_RECT_F br = D2D1::RectF(originX + padX, boxTop, originX + width - padX, boxTop + m_agyWork.summaryBoxH);
        D2D1_ROUNDED_RECT boxRR = D2D1::RoundedRect(br, 10.0f, 10.0f);
        m_brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.26f));
        m_d2dContext->FillRoundedRectangle(boxRR, m_brush.Get());
        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.09f));
        m_d2dContext->DrawRoundedRectangle(boxRR, m_brush.Get(), 1.0f);
        if (m_a2uiCaptionFormat) {
            std::wstring clipped = m_agyWork.summaryW.size() > 900
                ? (m_agyWork.summaryW.substr(0, 897) + L"...")
                : m_agyWork.summaryW;
            m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.86f));
            m_d2dContext->DrawTextW(
                clipped.c_str(), (UINT32)clipped.size(), m_a2uiCaptionFormat.Get(),
                D2D1::RectF(br.left + 9.0f, br.top + 7.0f, br.right - 9.0f, br.bottom - 6.0f),
                m_brush.Get(),
                D2D1_DRAW_TEXT_OPTIONS_CLIP
            );
        }
    }
}

void PillRenderer::drawAgyWarmChip(float originX, float originY, float width, float clipTop, float clipBot) {
    if (!shouldShowAgyWarmChip()) {
        m_agyWarm.hasCloseBtn = false;
        return;
    }
    const float chipH = 26.0f;
    if (originY + chipH < clipTop - 8.0f || originY > clipBot + 8.0f) return;
    if (!m_d2dContext || !m_brush || !m_a2uiCaptionFormat || !m_dwriteFactory) return;

    std::wstring textW = L"Antigravity warm";
    if (!m_agyWarm.labelW.empty()) {
        std::wstring shortLbl = m_agyWarm.labelW.size() > 26
            ? (m_agyWarm.labelW.substr(0, 23) + L"...")
            : m_agyWarm.labelW;
        textW += L" \u00B7 " + shortLbl;
    }

    float textWMeas = 130.0f;
    ComPtr<IDWriteTextLayout> tl;
    if (SUCCEEDED(m_dwriteFactory->CreateTextLayout(
            textW.c_str(), (UINT32)textW.size(), m_a2uiCaptionFormat.Get(),
            std::max(100.0f, width - 64.0f), 24.0f, &tl))) {
        DWRITE_TEXT_METRICS tm{};
        if (SUCCEEDED(tl->GetMetrics(&tm))) {
            textWMeas = std::ceil(tm.widthIncludingTrailingWhitespace);
        }
    }

    float chipW = std::min(width, 38.0f + textWMeas + 26.0f);
    D2D1_RECT_F cr = D2D1::RectF(originX, originY, originX + chipW, originY + chipH);
    D2D1_ROUNDED_RECT chipRR = D2D1::RoundedRect(cr, 13.0f, 13.0f);

    m_brush->SetColor(D2D1::ColorF(0.06f, 0.72f, 0.50f, 0.10f));
    m_d2dContext->FillRoundedRectangle(chipRR, m_brush.Get());
    m_brush->SetColor(D2D1::ColorF(0.20f, 0.83f, 0.60f, 0.30f));
    m_d2dContext->DrawRoundedRectangle(chipRR, m_brush.Get(), 1.0f);

    float cx = originX + 8.0f;
    float cy = originY + chipH * 0.5f;

    ID2D1Bitmap* agyBmp = m_icons.resolveConnectorIcon("", "antigravity_work");
    if (agyBmp) {
        m_d2dContext->DrawBitmap(
            agyBmp,
            D2D1::RectF(cx, cy - 6.5f, cx + 13.0f, cy + 6.5f),
            0.95f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR
        );
        cx += 17.0f;
    }

    // Static emerald warm dot (no blinking)
    m_brush->SetColor(D2D1::ColorF(0.20f, 0.83f, 0.60f, 0.90f));
    m_d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 3.0f, cy), 2.8f, 2.8f), m_brush.Get());
    cx += 11.0f;

    if (tl) {
        m_brush->SetColor(D2D1::ColorF(0.95f, 0.99f, 0.97f, 0.90f));
        m_d2dContext->DrawTextLayout(D2D1::Point2F(cx, originY + 4.5f), tl.Get(), m_brush.Get());
    }

    float btnR = originX + chipW - 5.0f;
    float btnL = btnR - 17.0f;
    float btnT = originY + 4.5f;
    float btnB = btnT + 17.0f;
    m_agyWarm.closeBtnRect = D2D1::RectF(btnL - originX, btnT - originY, btnR - originX, btnB - originY);
    m_agyWarm.hasCloseBtn = true;

    D2D1_ELLIPSE closeEl = D2D1::Ellipse(D2D1::Point2F((btnL + btnR) * 0.5f, (btnT + btnB) * 0.5f), 8.0f, 8.0f);
    m_brush->SetColor(m_agyWarm.hoverCloseBtn
        ? D2D1::ColorF(0.94f, 0.27f, 0.27f, 0.28f)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f));
    m_d2dContext->FillEllipse(closeEl, m_brush.Get());

    float xcx = (btnL + btnR) * 0.5f;
    float xcy = (btnT + btnB) * 0.5f;
    m_brush->SetColor(m_agyWarm.hoverCloseBtn
        ? D2D1::ColorF(1.0f, 0.80f, 0.80f, 0.98f)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.72f));
    m_d2dContext->DrawLine(D2D1::Point2F(xcx - 3.0f, xcy - 3.0f), D2D1::Point2F(xcx + 3.0f, xcy + 3.0f), m_brush.Get(), 1.35f);
    m_d2dContext->DrawLine(D2D1::Point2F(xcx + 3.0f, xcy - 3.0f), D2D1::Point2F(xcx - 3.0f, xcy + 3.0f), m_brush.Get(), 1.35f);
}

void PillRenderer::rebuildResponseLayout() {
    m_responseDoc.clear();
    m_responseDocDirty = false;
    if (!m_dwriteFactory || !m_responseFormat) return;
    if (!m_responseRawW.empty()) {
        float textBoxW = kResponsePillW - kResponseSidePad * 2.0f;
        m_responseDoc.build(m_responseRawW, textBoxW, makeMarkdownResources());
    }
    updateResponseMetrics();
}

void PillRenderer::rebuildInputLayout() {
    m_inputLayout.Reset();
    m_inputContentH = 24.0f;
    m_frameDirty = true;
    if (m_inputText.empty()) {
        m_inputScrollY = 0.0f;
        m_followupTypingOpen = false;
        return;
    }
    if (!m_dwriteFactory || !m_inputFormat) return;

    float boxW = computeInputBoxWidth();
    if (SUCCEEDED(m_dwriteFactory->CreateTextLayout(
        m_inputText.c_str(),
        (UINT32)m_inputText.size(),
        m_inputFormat.Get(),
        boxW,
        10000.0f,
        &m_inputLayout
    ))) {
        ComPtr<IDWriteTextLayout1> layout1;
        if (SUCCEEDED(m_inputLayout.As(&layout1))) {
            layout1->SetCharacterSpacing(-0.15f, 0.0f, 0.0f, { 0, (UINT32)m_inputText.size() });
        }
        DWRITE_TEXT_METRICS tm{};
        if (SUCCEEDED(m_inputLayout->GetMetrics(&tm))) {
            m_inputContentH = std::max(24.0f, std::ceil(tm.height));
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
    if (m_liveMode) return false;

    // Route typing into focused inline A2UI TextField first
    if (m_phase == PillPhase::Responding && m_a2ui.hasFocusedTextField()) {
        float prevH = m_a2ui.totalHeight();
        if (m_a2ui.onChar(ch, makeA2uiResources())) {
            if (std::fabs(m_a2ui.totalHeight() - prevH) > 0.5f) {
                updateResponseMetrics();
            }
            m_responseLayerDirty = true;
            m_frameDirty = true;
            return true;
        }
        return false;
    }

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
    if (m_phase == PillPhase::Responding) {
        scrollToFollowupBar();
    }
    rebuildInputLayout();
    if (m_phase == PillPhase::Responding) {
        scrollToFollowupBar();
    }
    return true;
}

void PillRenderer::pasteFromClipboard() {
    if (!OpenClipboard(m_hwnd)) return;
    HANDLE hData = GetClipboardData(CF_UNICODETEXT);
    if (hData) {
        const wchar_t* psz = static_cast<const wchar_t*>(GlobalLock(hData));
        if (psz) {
            std::wstring raw(psz);
            GlobalUnlock(hData);
            std::wstring pasted;
            pasted.reserve(raw.size());
            for (size_t i = 0; i < raw.size(); ++i) {
                wchar_t c = raw[i];
                if (c == L'\r') {
                    pasted.push_back(L'\n');
                    if (i + 1 < raw.size() && raw[i + 1] == L'\n') ++i;
                } else if (c == L'\t') {
                    pasted.push_back(L' ');
                } else {
                    pasted.push_back(c);
                }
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
                if (m_phase == PillPhase::Responding) {
                    scrollToFollowupBar();
                }
            }
        }
    }
    CloseClipboard();
}

void PillRenderer::copyTextToClipboard(const std::wstring& text) {
    if (text.empty()) return;
    if (!OpenClipboard(m_hwnd)) return;
    EmptyClipboard();
    size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hMem) {
        void* dst = GlobalLock(hMem);
        if (dst) {
            std::memcpy(dst, text.c_str(), bytes);
            GlobalUnlock(hMem);
            SetClipboardData(CF_UNICODETEXT, hMem);
        }
    }
    CloseClipboard();
}

void PillRenderer::copyToClipboard() {
    std::wstring toCopy = (!m_inputText.empty() && m_selectAll) ? m_inputText : m_responseRawW;
    copyTextToClipboard(toCopy);
}

bool PillRenderer::onKeyDown(WPARAM vk, std::string& outSubmittedCommand) {
    outSubmittedCommand.clear();
    bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;

    if (m_phase != PillPhase::Input && m_phase != PillPhase::Responding) {
        return false;
    }

    if (m_phase == PillPhase::Responding && m_a2ui.hasFocusedTextField()) {
        float prevH = m_a2ui.totalHeight();
        if (m_a2ui.onKeyDown(vk, makeA2uiResources())) {
            if (std::fabs(m_a2ui.totalHeight() - prevH) > 0.5f) {
                updateResponseMetrics();
            }
            m_responseLayerDirty = true;
            m_frameDirty = true;
            return false;
        }
    }

    if (ctrl) {
        if (vk == 'A') {
            m_selectAll = !m_inputText.empty();
            m_caretPos = m_inputText.size();
            m_caretBlinkTime = 0.0f;
            m_frameDirty = true;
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
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            if (shift) {
                if (m_selectAll) {
                    m_inputText.clear();
                    m_caretPos = 0;
                    m_selectAll = false;
                }
                m_inputText.insert(m_caretPos, 1, L'\n');
                m_caretPos++;
                m_caretBlinkTime = 0.0f;
                rebuildInputLayout();
                if (m_phase == PillPhase::Responding) {
                    scrollToFollowupBar();
                }
                return false;
            }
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
            m_frameDirty = true;
            return false;

        case VK_RIGHT:
            m_selectAll = false;
            if (m_caretPos < m_inputText.size()) m_caretPos++;
            m_caretBlinkTime = 0.0f;
            m_frameDirty = true;
            return false;

        case VK_HOME:
            m_selectAll = false;
            m_caretPos = 0;
            m_caretBlinkTime = 0.0f;
            m_frameDirty = true;
            return false;

        case VK_END:
            m_selectAll = false;
            m_caretPos = m_inputText.size();
            m_caretBlinkTime = 0.0f;
            m_frameDirty = true;
            return false;

        case VK_UP:
            if (!m_inputText.empty() && m_inputLayout) {
                m_selectAll = false;
                FLOAT cx = 0.0f, cy = 0.0f;
                DWRITE_HIT_TEST_METRICS htm{};
                if (m_caretPos == 0 || m_caretPos < m_inputText.size() || m_inputText[m_caretPos - 1] == L'\n') {
                    m_inputLayout->HitTestTextPosition((UINT32)m_caretPos, FALSE, &cx, &cy, &htm);
                } else {
                    m_inputLayout->HitTestTextPosition((UINT32)(m_caretPos - 1), TRUE, &cx, &cy, &htm);
                }
                if (cy >= 12.0f) {
                    BOOL isTrailing = FALSE, isInside = FALSE;
                    DWRITE_HIT_TEST_METRICS hit{};
                    if (SUCCEEDED(m_inputLayout->HitTestPoint(cx, cy - 12.0f, &isTrailing, &isInside, &hit))) {
                        m_caretPos = std::min(m_inputText.size(), (size_t)(hit.textPosition + (isTrailing ? 1 : 0)));
                    }
                } else {
                    m_caretPos = 0;
                }
                m_caretBlinkTime = 0.0f;
                m_frameDirty = true;
            } else if (m_phase == PillPhase::Responding) {
                applyResponseScrollDelta(-48.0f);
                m_frameDirty = true;
            }
            return false;

        case VK_DOWN:
            if (!m_inputText.empty() && m_inputLayout) {
                m_selectAll = false;
                FLOAT cx = 0.0f, cy = 0.0f;
                DWRITE_HIT_TEST_METRICS htm{};
                if (m_caretPos == 0 || m_caretPos < m_inputText.size() || m_inputText[m_caretPos - 1] == L'\n') {
                    m_inputLayout->HitTestTextPosition((UINT32)m_caretPos, FALSE, &cx, &cy, &htm);
                } else {
                    m_inputLayout->HitTestTextPosition((UINT32)(m_caretPos - 1), TRUE, &cx, &cy, &htm);
                }
                FLOAT lineH = (htm.height > 4.0f) ? htm.height : 22.0f;
                BOOL isTrailing = FALSE, isInside = FALSE;
                DWRITE_HIT_TEST_METRICS hit{};
                if (SUCCEEDED(m_inputLayout->HitTestPoint(cx, cy + lineH + 4.0f, &isTrailing, &isInside, &hit))) {
                    m_caretPos = std::min(m_inputText.size(), (size_t)(hit.textPosition + (isTrailing ? 1 : 0)));
                }
                m_caretBlinkTime = 0.0f;
                m_frameDirty = true;
            } else if (m_phase == PillPhase::Responding) {
                applyResponseScrollDelta(48.0f);
                m_frameDirty = true;
            }
            return false;

        default:
            return false;
    }
}

bool PillRenderer::onMouseMove(int clientX, int clientY, CardAction& outCardAction) {
    outCardAction = {};
    if (m_phase == PillPhase::Hidden) return false;

    float offsetX = ((float)m_canvasPhysW - (float)m_lastWinW) * 0.5f;
    float cx = ((float)clientX + offsetX) / m_dpiScale;
    float cy = (float)clientY / m_dpiScale;

    float pillW = m_pillW.value;
    float pillH = m_pillH.value;
    float pillLeft = (kCanvasLogicalW - pillW) * 0.5f;
    float pillTop = kShadowPadLogical + std::max(0.0f, (kInputPillH - pillH) * 0.5f);

    // Track hover on right-end Live / Keyboard action button (Input & Keyboard Responding)
    // and on the full-bottom clickable glow region (Live Responding)
    bool prevHoverLiveBtn = m_hoverLiveBtn;
    bool prevHoverBottomGlow = m_hoverBottomGlow;
    m_hoverLiveBtn = false;
    m_hoverBottomGlow = false;
    if (m_phase == PillPhase::Input) {
        m_hoverLiveBtn = hitTestCmdActionBtn(cx, cy, pillLeft, pillTop, pillW, pillH);
    } else if (m_phase == PillPhase::Responding) {
        if (m_liveMode) {
            m_hoverBottomGlow = hitTestBottomGlowZone(cx, cy, pillLeft, pillTop, pillW, pillH);
            m_respHoverGlow.target = m_hoverBottomGlow ? 1.0f : 0.0f;
            m_respHintSpring.target = m_hoverBottomGlow ? 1.0f : 0.0f;
            if (m_hoverBottomGlow) {
                float nx = std::clamp(((cx - pillLeft) / std::max(1.0f, pillW)) * 2.0f - 1.0f, -0.88f, 0.88f);
                m_respHoverX.target = nx;
            } else {
                m_respHoverX.target = 0.0f;
            }
        } else {
            m_respHoverGlow.target = 0.0f;
            m_respHintSpring.target = 0.0f;
            if (m_respBarShell.value > 0.55f) {
                float viewportTop = pillTop + kResponseTopPad;
                float barW = std::min(kFollowupPillW, std::max(120.0f, pillW - kResponseSidePad * 2.0f));
                float barH = targetFollowupPillH();
                float barTop = viewportTop - m_responseScrollY + followupSectionOffsetY() + m_respBarOffsetY.value;
                float barLeft = pillLeft + (pillW - barW) * 0.5f;
                m_hoverLiveBtn = hitTestCmdActionBtn(cx, cy, barLeft, barTop, barW, barH);
            }
        }
    }
    if (m_hoverLiveBtn != prevHoverLiveBtn || m_hoverBottomGlow != prevHoverBottomGlow) {
        m_frameDirty = true;
    }
    if (m_hoverLiveBtn || m_hoverBottomGlow) {
        SetCursor(LoadCursor(nullptr, IDC_HAND));
    }

    // Track hover anywhere on the glass response bubble to reveal the internal command pill
    if (m_phase == PillPhase::Responding) {
        if (m_cards.isDraggingSlider()) {
            float docX = cx - (pillLeft + kResponseSidePad);
            float docY = cy - (pillTop + kResponseTopPad) + m_responseScrollY;
            m_cards.onMouseMove(docX, docY - cardsSectionOffsetY(), makeCardResources(), outCardAction);
            m_responseLayerDirty = true;
            m_frameDirty = true;
            return outCardAction.kind != CardAction::Kind::None;
        }
        if (m_a2ui.isDraggingSlider()) {
            float docX = cx - (pillLeft + kResponseSidePad);
            float docY = cy - (pillTop + kResponseTopPad) + m_responseScrollY;
            float prevH = m_a2ui.totalHeight();
            m_a2ui.onMouseMove(docX, docY - a2uiSectionOffsetY(), makeA2uiResources());
            if (std::fabs(m_a2ui.totalHeight() - prevH) > 0.5f) {
                updateResponseMetrics();
            }
            m_responseLayerDirty = true;
            m_frameDirty = true;
            return false;
        }
        m_hoverFollowupZone = (cx >= pillLeft && cx <= pillLeft + pillW &&
                               cy >= pillTop && cy <= pillTop + pillH);
        FollowupGeom fg = computeFollowupGeom(pillW, pillH);
        bool overFloatingPill = (!m_liveMode && m_respBarShell.value > 0.3f && fg.active && fg.opacity > 0.2f &&
            cx >= (fg.centerX - fg.width * 0.5f) && cx <= (fg.centerX + fg.width * 0.5f) &&
            cy >= (fg.centerY - fg.height * 0.5f) && cy <= (fg.centerY + fg.height * 0.5f)) ||
            m_hoverBottomGlow;
        if (m_hoverFollowupZone && !overFloatingPill) {
            float docX = cx - (pillLeft + kResponseSidePad);
            float docY = cy - (pillTop + kResponseTopPad) + m_responseScrollY;
            bool hoverChanged = m_responseDoc.onHover(docX, docY);
            if (!m_cards.empty()) {
                hoverChanged |= m_cards.onMouseMove(docX, docY - cardsSectionOffsetY(), makeCardResources(), outCardAction);
            }
            if (!m_a2ui.empty()) {
                hoverChanged |= m_a2ui.onMouseMove(docX, docY - a2uiSectionOffsetY(), makeA2uiResources());
            }
            if (m_agyWork.active) {
                float ax = docX;
                float ay = docY - agyWorkSectionOffsetY();
                auto inRect = [](const D2D1_RECT_F& r, float x, float y) {
                    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
                };
                bool hStop = m_agyWork.hasStopBtn && inRect(m_agyWork.stopBtnRect, ax, ay);
                bool hAll  = m_agyWork.hasShowAllBtn && inRect(m_agyWork.showAllBtnRect, ax, ay);
                bool hSum  = m_agyWork.hasSummaryBtn && inRect(m_agyWork.summaryBtnRect, ax, ay);
                if (hStop != m_agyWork.hoverStopBtn || hAll != m_agyWork.hoverShowAllBtn || hSum != m_agyWork.hoverSummaryBtn) {
                    m_agyWork.hoverStopBtn = hStop;
                    m_agyWork.hoverShowAllBtn = hAll;
                    m_agyWork.hoverSummaryBtn = hSum;
                    hoverChanged = true;
                }
            }
            if (shouldShowAgyWarmChip() && m_agyWarm.hasCloseBtn) {
                float wx = docX;
                float wy = docY - agyWarmChipOffsetY();
                bool hClose = (wx >= m_agyWarm.closeBtnRect.left && wx <= m_agyWarm.closeBtnRect.right &&
                               wy >= m_agyWarm.closeBtnRect.top && wy <= m_agyWarm.closeBtnRect.bottom);
                if (hClose != m_agyWarm.hoverCloseBtn) {
                    m_agyWarm.hoverCloseBtn = hClose;
                    hoverChanged = true;
                }
            } else if (m_agyWarm.hoverCloseBtn) {
                m_agyWarm.hoverCloseBtn = false;
                hoverChanged = true;
            }
            if (hoverChanged) {
                m_responseLayerDirty = true;
                m_frameDirty = true;
            }
        } else {
            bool hoverChanged = m_responseDoc.onHover(-1000.0f, -1000.0f);
            if (!m_cards.empty()) {
                CardAction dummy{};
                hoverChanged |= m_cards.onMouseMove(-1000.0f, -1000.0f, makeCardResources(), dummy);
            }
            if (!m_a2ui.empty()) {
                hoverChanged |= m_a2ui.onMouseMove(-1000.0f, -1000.0f, makeA2uiResources());
            }
            if (m_agyWork.hoverStopBtn || m_agyWork.hoverShowAllBtn || m_agyWork.hoverSummaryBtn || m_agyWarm.hoverCloseBtn) {
                m_agyWork.hoverStopBtn = false;
                m_agyWork.hoverShowAllBtn = false;
                m_agyWork.hoverSummaryBtn = false;
                m_agyWarm.hoverCloseBtn = false;
                hoverChanged = true;
            }
            if (hoverChanged) {
                m_responseLayerDirty = true;
                m_frameDirty = true;
            }
        }
    } else {
        m_hoverFollowupZone = false;
    }
    return outCardAction.kind != CardAction::Kind::None;
}

bool PillRenderer::onMouseDown(int clientX, int clientY, std::string& outSubmittedCommand, A2UIAction& outA2uiAction, CardAction& outCardAction) {
    outSubmittedCommand.clear();
    outA2uiAction = {};
    outCardAction = {};
    CardAction hoverAct{};
    onMouseMove(clientX, clientY, hoverAct);

    // Check Live / Keyboard triggers FIRST in Input & Responding phases:
    // - Input: right-end Live / Keyboard button
    // - Responding (Live): clicking or tapping anywhere in the glowing bottom region returns the command bar
    // - Responding (Keyboard): right-end Live orb button melts the bar into the full-bottom glow
    if (m_phase == PillPhase::Input || m_phase == PillPhase::Responding) {
        float offsetX = ((float)m_canvasPhysW - (float)m_lastWinW) * 0.5f;
        float cx = ((float)clientX + offsetX) / m_dpiScale;
        float cy = (float)clientY / m_dpiScale;
        float pillW = m_pillW.value;
        float pillH = m_pillH.value;
        float pillLeft = (kCanvasLogicalW - pillW) * 0.5f;
        float pillTop = kShadowPadLogical + std::max(0.0f, (kInputPillH - pillH) * 0.5f);

        if (m_phase == PillPhase::Input) {
            if (hitTestCmdActionBtn(cx, cy, pillLeft, pillTop, pillW, pillH)) {
                toggleLiveMode();
                return false;
            }
        } else if (m_liveMode) {
            if (hitTestBottomGlowZone(cx, cy, pillLeft, pillTop, pillW, pillH)) {
                float clickNormX = std::clamp(((cx - pillLeft) / std::max(1.0f, pillW)) * 2.0f - 1.0f, -0.90f, 0.90f);
                toggleLiveMode(clickNormX);
                return false;
            }
        } else if (m_respBarShell.value > 0.55f) {
            float viewportTop = pillTop + kResponseTopPad;
            float barW = std::min(kFollowupPillW, std::max(120.0f, pillW - kResponseSidePad * 2.0f));
            float barH = targetFollowupPillH();
            float barTop = viewportTop - m_responseScrollY + followupSectionOffsetY() + m_respBarOffsetY.value;
            float barLeft = pillLeft + (pillW - barW) * 0.5f;
            if (hitTestCmdActionBtn(cx, cy, barLeft, barTop, barW, barH)) {
                float orbX = barLeft + barW - barH * 0.5f;
                float clickNormX = std::clamp(((orbX - pillLeft) / std::max(1.0f, pillW)) * 2.0f - 1.0f, -0.90f, 0.90f);
                toggleLiveMode(clickNormX);
                return false;
            }
        }
    }

    // Check dedicated native cards, inline A2UI widgets, Antigravity card & warm chip (outside the floating follow-up command bar)
    if (m_phase == PillPhase::Responding && (!m_cards.empty() || !m_a2ui.empty() || m_agyWork.active || shouldShowAgyWarmChip())) {
        float offsetX = ((float)m_canvasPhysW - (float)m_lastWinW) * 0.5f;
        float cx = ((float)clientX + offsetX) / m_dpiScale;
        float cy = (float)clientY / m_dpiScale;
        float pillW = m_pillW.value;
        float pillH = m_pillH.value;
        float pillLeft = (kCanvasLogicalW - pillW) * 0.5f;
        float pillTop = kShadowPadLogical + std::max(0.0f, (kInputPillH - pillH) * 0.5f);

        FollowupGeom fg = computeFollowupGeom(pillW, pillH);
        bool inFloatingPill = fg.active && fg.opacity > 0.2f &&
            cx >= (fg.centerX - fg.width * 0.5f) && cx <= (fg.centerX + fg.width * 0.5f) &&
            cy >= (fg.centerY - fg.height * 0.5f) && cy <= (fg.centerY + fg.height * 0.5f);

        if (!inFloatingPill) {
            float docX = cx - (pillLeft + kResponseSidePad);
            float docY = cy - (pillTop + kResponseTopPad) + m_responseScrollY;

            if (!m_cards.empty()) {
                CardAction cAct{};
                if (m_cards.onMouseDown(docX, docY - cardsSectionOffsetY(), m_elapsedTime, makeCardResources(), cAct)) {
                    updateResponseMetrics();
                    if (m_cards.isDraggingSlider()) {
                        SetCapture(m_hwnd);
                    }
                    if (cAct.kind == CardAction::Kind::CopyText && !cAct.text.empty()) {
                        copyTextToClipboard(utf8_to_wide(cAct.text));
                        return false;
                    }
                    if (cAct.kind == CardAction::Kind::OpenUrl && !cAct.text.empty()) {
                        std::wstring u = utf8_to_wide(cAct.text);
                        if (u.rfind(L"http://", 0) == 0 || u.rfind(L"https://", 0) == 0) {
                            ShellExecuteW(nullptr, L"open", u.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                        }
                        return false;
                    }
                    if (cAct.kind != CardAction::Kind::None) {
                        outCardAction = std::move(cAct);
                        return true;
                    }
                    return false;
                }
            }

            if (!m_a2ui.empty()) {
                A2UIAction action;
                std::wstring copyTxt, prefillTxt;
                if (m_a2ui.onMouseDown(docX, docY - a2uiSectionOffsetY(), makeA2uiResources(), action, copyTxt, prefillTxt)) {
                    updateResponseMetrics();
                    if (m_a2ui.isDraggingSlider()) {
                        SetCapture(m_hwnd);
                    }
                    if (!copyTxt.empty()) {
                        copyTextToClipboard(copyTxt);
                    }
                    if (!prefillTxt.empty()) {
                        m_inputText = prefillTxt;
                        m_caretPos = m_inputText.size();
                        m_selectAll = false;
                        m_followupTypingOpen = true;
                        rebuildInputLayout();
                    }
                    if (!action.actionId.empty()) {
                        outA2uiAction = std::move(action);
                        return true;
                    }
                    return false;
                }
            }

            if (m_agyWork.active) {
                float ax = docX;
                float ay = docY - agyWorkSectionOffsetY();
                auto inRect = [](const D2D1_RECT_F& r, float x, float y) {
                    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
                };
                if (m_agyWork.hasStopBtn && !m_agyWork.stopping && inRect(m_agyWork.stopBtnRect, ax, ay)) {
                    m_agyWork.stopping = true;
                    relayoutAgyWorkCard(kResponsePillW - kResponseSidePad * 2.0f);
                    updateResponseMetrics();
                    outCardAction.kind = CardAction::Kind::AgyStopTask;
                    outCardAction.text = m_agyWork.jobId;
                    return true;
                }
                if (m_agyWork.hasShowAllBtn && inRect(m_agyWork.showAllBtnRect, ax, ay)) {
                    m_agyWork.showAllSteps = !m_agyWork.showAllSteps;
                    relayoutAgyWorkCard(kResponsePillW - kResponseSidePad * 2.0f);
                    updateResponseMetrics();
                    float viewportH = std::clamp(totalResponseDocH(), kResponseMinViewportH, kResponseMaxViewportH);
                    m_pillH.target = kResponseTopPad + viewportH + kResponseBottomPad;
                    return false;
                }
                if (m_agyWork.hasSummaryBtn && inRect(m_agyWork.summaryBtnRect, ax, ay)) {
                    m_agyWork.showSummary = !m_agyWork.showSummary;
                    relayoutAgyWorkCard(kResponsePillW - kResponseSidePad * 2.0f);
                    updateResponseMetrics();
                    float viewportH = std::clamp(totalResponseDocH(), kResponseMinViewportH, kResponseMaxViewportH);
                    m_pillH.target = kResponseTopPad + viewportH + kResponseBottomPad;
                    return false;
                }
            }

            if (shouldShowAgyWarmChip() && m_agyWarm.hasCloseBtn) {
                float wx = docX;
                float wy = docY - agyWarmChipOffsetY();
                if (wx >= m_agyWarm.closeBtnRect.left && wx <= m_agyWarm.closeBtnRect.right &&
                    wy >= m_agyWarm.closeBtnRect.top && wy <= m_agyWarm.closeBtnRect.bottom) {
                    m_agyWarm.warm = false;
                    m_agyWarm.hoverCloseBtn = false;
                    m_agyWarm.hasCloseBtn = false;
                    updateResponseMetrics();
                    float viewportH = std::clamp(totalResponseDocH(), kResponseMinViewportH, kResponseMaxViewportH);
                    m_pillH.target = kResponseTopPad + viewportH + kResponseBottomPad;
                    outCardAction.kind = CardAction::Kind::AgyCloseSession;
                    return true;
                }
            }
        } else {
            m_a2ui.clearFocus();
        }
    }

    return false;
}

bool PillRenderer::onMouseUp(int clientX, int clientY, CardAction& outCardAction) {
    outCardAction = {};
    if (m_cards.isDraggingSlider()) {
        float offsetX = ((float)m_canvasPhysW - (float)m_lastWinW) * 0.5f;
        float cx = ((float)clientX + offsetX) / m_dpiScale;
        float cy = (float)clientY / m_dpiScale;
        float pillLeft = (kCanvasLogicalW - m_pillW.value) * 0.5f;
        float pillTop = kShadowPadLogical + std::max(0.0f, (kInputPillH - m_pillH.value) * 0.5f);
        float docX = cx - (pillLeft + kResponseSidePad);
        float docY = cy - (pillTop + kResponseTopPad) + m_responseScrollY;
        m_cards.onMouseUp(docX, docY - cardsSectionOffsetY(), makeCardResources(), outCardAction);
        if (GetCapture() == m_hwnd) ReleaseCapture();
        m_responseLayerDirty = true;
        m_frameDirty = true;
        return outCardAction.kind != CardAction::Kind::None;
    }
    if (m_a2ui.isDraggingSlider()) {
        m_a2ui.onMouseUp();
        if (GetCapture() == m_hwnd) ReleaseCapture();
        m_responseLayerDirty = true;
        m_frameDirty = true;
        return false;
    }
    // Handle regular click (interactive markdown Copy / Link or input caret placement)
    if (m_phase == PillPhase::Input || m_phase == PillPhase::Responding) {
        float offsetX = ((float)m_canvasPhysW - (float)m_lastWinW) * 0.5f;
        float cx = ((float)clientX + offsetX) / m_dpiScale;
        float cy = (float)clientY / m_dpiScale;

        if (m_phase == PillPhase::Responding) {
            float pillLeft = (kCanvasLogicalW - m_pillW.value) * 0.5f;
            float pillTop = kShadowPadLogical + std::max(0.0f, (kInputPillH - m_pillH.value) * 0.5f);
            FollowupGeom fg = computeFollowupGeom(m_pillW.value, m_pillH.value);
            bool inFloatingPill = fg.active && fg.opacity > 0.2f &&
                cx >= (fg.centerX - fg.width * 0.5f) && cx <= (fg.centerX + fg.width * 0.5f) &&
                cy >= (fg.centerY - fg.height * 0.5f) && cy <= (fg.centerY + fg.height * 0.5f);

            bool inBottomGlow = m_liveMode && hitTestBottomGlowZone(cx, cy, pillLeft, pillTop, m_pillW.value, m_pillH.value);
            if (!inFloatingPill && !inBottomGlow && m_respTransitionTime >= 0.25f) {
                float docX = cx - (pillLeft + kResponseSidePad);
                float docY = cy - (pillTop + kResponseTopPad) + m_responseScrollY;
                std::wstring copiedCode, clickedUrl;
                if (m_responseDoc.onClick(docX, docY, m_elapsedTime, copiedCode, clickedUrl)) {
                    if (!copiedCode.empty()) {
                        copyTextToClipboard(copiedCode);
                        m_codeCopiedUntilTime = m_elapsedTime + 1.85f;
                        m_responseLayerDirty = true;
                        m_frameDirty = true;
                    } else if (!clickedUrl.empty() &&
                               (clickedUrl.rfind(L"http://", 0) == 0 || clickedUrl.rfind(L"https://", 0) == 0)) {
                        ShellExecuteW(nullptr, L"open", clickedUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    }
                    return false;
                }
            }
        }

        m_selectAll = false;
        m_caretBlinkTime = 0.0f;
        m_frameDirty = true;
        if (m_inputLayout) {
            float barLeft = (kCanvasLogicalW - m_pillW.value) * 0.5f;
            float barTop = kShadowPadLogical + std::max(0.0f, (kInputPillH - m_pillH.value) * 0.5f);
            float barH = m_pillH.value;
            if (m_phase == PillPhase::Responding) {
                FollowupGeom fg = computeFollowupGeom(m_pillW.value, m_pillH.value);
                if (!fg.active) return false;
                barLeft = fg.centerX - fg.width * 0.5f;
                barTop = fg.centerY - fg.height * 0.5f;
                barH = fg.height;
            }
            float textStartX = barLeft + 32.0f;
            float innerH = std::max(24.0f, barH - 28.0f);
            float textStartY = (m_inputContentH <= innerH)
                ? barTop
                : (barTop + 14.0f - m_inputScrollY);

            BOOL isTrailing = FALSE, isInside = FALSE;
            DWRITE_HIT_TEST_METRICS htm{};
            if (SUCCEEDED(m_inputLayout->HitTestPoint(cx - textStartX, cy - textStartY, &isTrailing, &isInside, &htm))) {
                m_caretPos = std::min(m_inputText.size(), (size_t)(htm.textPosition + (isTrailing ? 1 : 0)));
            }
        }
    }
    return false;
}

void PillRenderer::onCaptureChanged() {
    if (m_cards.isDraggingSlider()) {
        CardAction dummy{};
        m_cards.onMouseUp(0.0f, 0.0f, makeCardResources(), dummy);
    }
    m_a2ui.onMouseUp();
}

void PillRenderer::onMouseWheel(int delta) {
    if (m_phase != PillPhase::Responding) return;
    float step = -((float)delta / (float)WHEEL_DELTA) * 56.0f;
    applyResponseScrollDelta(step);
    m_frameDirty = true;
}

void PillRenderer::onMouseLeave() {
    bool hadHover = m_hoverLiveBtn || m_hoverBottomGlow;
    m_hoverFollowupZone = false;
    m_hoverLiveBtn = false;
    m_hoverBottomGlow = false;
    m_respHoverGlow.target = 0.0f;
    m_respHintSpring.target = 0.0f;
    m_respHoverX.target = 0.0f;
    bool hoverChanged = m_responseDoc.onHover(-1000.0f, -1000.0f);
    if (!m_cards.empty()) {
        CardAction dummy{};
        hoverChanged |= m_cards.onMouseMove(-1000.0f, -1000.0f, makeCardResources(), dummy);
    }
    if (!m_a2ui.empty()) {
        hoverChanged |= m_a2ui.onMouseMove(-1000.0f, -1000.0f, makeA2uiResources());
    }
    if (hoverChanged && m_phase == PillPhase::Responding) {
        m_responseLayerDirty = true;
        m_frameDirty = true;
    } else if (hadHover) {
        m_frameDirty = true;
    }
}

RECT PillRenderer::computeActiveBackdropCanvasRect() const {
    float spanW = std::max(std::max(m_pillW.value, m_pillW.target), m_prevRenderedPillW);
    float spanH = std::max(std::max(m_pillH.value, m_pillH.target), m_prevRenderedPillH);
    spanW = std::clamp(spanW, 36.0f, kCanvasLogicalW);
    spanH = std::clamp(spanH, 36.0f, kCanvasLogicalH);

    float pillLeft = (kCanvasLogicalW - spanW) * 0.5f;
    float pillTop = kShadowPadLogical + std::max(0.0f, (kInputPillH - spanH) * 0.5f);
    // Pad generously for optical rim refraction (19 * dpi) + 3-level Dual-Kawase pyramid reach
    constexpr float kBackdropPadLogical = 48.0f;

    int l = std::clamp((int)std::floor((pillLeft - kBackdropPadLogical) * m_dpiScale), 0, (int)m_canvasPhysW);
    int t = std::clamp((int)std::floor((pillTop - kBackdropPadLogical) * m_dpiScale), 0, (int)m_canvasPhysH);
    int r = std::clamp((int)std::ceil((pillLeft + spanW + kBackdropPadLogical) * m_dpiScale), 0, (int)m_canvasPhysW);
    int b = std::clamp((int)std::ceil((pillTop + spanH + kBackdropPadLogical) * m_dpiScale), 0, (int)m_canvasPhysH);
    return { l, t, std::max(l + 1, r), std::max(t + 1, b) };
}

void PillRenderer::runDualKawaseBlur(const RECT& activeCanvasRect) {
    if (!m_d3dContext || !m_backdropSharpSRV || !m_psBackdropKawaseDown || !m_psBackdropKawaseUp) return;

    auto drawBlurPass = [&](ID3D11ShaderResourceView* srcSRV, UINT srcW, UINT srcH, BlurTarget& dst, ID3D11PixelShader* ps, float offset, const D3D11_RECT& scissor) {
        D3D11_VIEWPORT vp{};
        vp.Width = (float)dst.width;
        vp.Height = (float)dst.height;
        vp.MaxDepth = 1.0f;

        ID3D11RenderTargetView* rtv = dst.rtv.Get();
        m_d3dContext->OMSetRenderTargets(1, &rtv, nullptr);
        m_d3dContext->RSSetViewports(1, &vp);
        if (m_scissorRS) {
            m_d3dContext->RSSetState(m_scissorRS.Get());
            m_d3dContext->RSSetScissorRects(1, &scissor);
        }

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(m_d3dContext->Map(m_cbBlur.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            auto* cb = static_cast<BlurCB*>(mapped.pData);
            cb->texelSize[0] = 1.0f / (float)std::max(1u, srcW);
            cb->texelSize[1] = 1.0f / (float)std::max(1u, srcH);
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

    auto makeScissor = [](const RECT& fullRc, int div, int padPx, UINT dstW, UINT dstH) -> D3D11_RECT {
        D3D11_RECT sc{};
        sc.left   = std::clamp((int)(fullRc.left / div) - padPx, 0, (int)dstW);
        sc.top    = std::clamp((int)(fullRc.top  / div) - padPx, 0, (int)dstH);
        sc.right  = std::clamp((int)((fullRc.right  + div - 1) / div) + padPx, 0, (int)dstW);
        sc.bottom = std::clamp((int)((fullRc.bottom + div - 1) / div) + padPx, 0, (int)dstH);
        return sc;
    };

    // 3-Level Dual-Kawase Pyramid (1/2 -> 1/4 -> 1/8 -> 1/4 -> 1/2), scissored with cascading margins
    // so upsample passes never sample outside freshly shaded regions.
    constexpr float kKawaseOffset = 1.55f;
    D3D11_RECT scHalfDown    = makeScissor(activeCanvasRect, 2, 24, m_blurHalf.width,    m_blurHalf.height);
    D3D11_RECT scQuarterDown = makeScissor(activeCanvasRect, 4, 12, m_blurQuarter.width, m_blurQuarter.height);
    D3D11_RECT scEighthDown  = makeScissor(activeCanvasRect, 8,  6, m_blurEighth.width,  m_blurEighth.height);
    D3D11_RECT scQuarterUp   = makeScissor(activeCanvasRect, 4,  8, m_blurQuarter.width, m_blurQuarter.height);
    D3D11_RECT scHalfUp      = makeScissor(activeCanvasRect, 2,  8, m_blurOut.width,     m_blurOut.height);

    drawBlurPass(m_backdropSharpSRV.Get(), m_canvasPhysW,        m_canvasPhysH,         m_blurHalf,    m_psBackdropKawaseDown.Get(), kKawaseOffset, scHalfDown);
    drawBlurPass(m_blurHalf.srv.Get(),     m_blurHalf.width,     m_blurHalf.height,     m_blurQuarter, m_psBackdropKawaseDown.Get(), kKawaseOffset, scQuarterDown);
    drawBlurPass(m_blurQuarter.srv.Get(),  m_blurQuarter.width,  m_blurQuarter.height,  m_blurEighth,  m_psBackdropKawaseDown.Get(), kKawaseOffset, scEighthDown);
    drawBlurPass(m_blurEighth.srv.Get(),   m_blurEighth.width,   m_blurEighth.height,   m_blurQuarter, m_psBackdropKawaseUp.Get(),   kKawaseOffset, scQuarterUp);
    drawBlurPass(m_blurQuarter.srv.Get(),  m_blurQuarter.width,  m_blurQuarter.height,  m_blurOut,     m_psBackdropKawaseUp.Get(),   kKawaseOffset, scHalfUp);

    m_d3dContext->RSSetState(nullptr);
    ID3D11RenderTargetView* nullRTV[] = { nullptr };
    m_d3dContext->OMSetRenderTargets(1, nullRTV, nullptr);
    m_blurredCanvasRect = activeCanvasRect;
}

void PillRenderer::renderGlassPass(float pillW, float pillH, float cornerR, float opacity, float thinkingAmt, const FollowupGeom& followup) {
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
        if (followup.active) {
            cb->pill2Center[0] = 0.0f;
            cb->pill2Center[1] = 0.0f;
            cb->pill2HalfSize[0] = 0.0f;
            cb->pill2HalfSize[1] = 0.0f;
            cb->pill2CornerR = 0.0f;
            cb->pill2Opacity = 0.0f;
            cb->bottomWarp = followup.bottomWarp * m_dpiScale;
            cb->pad2 = 0.0f;
        } else {
            cb->pill2Center[0] = 0.0f;
            cb->pill2Center[1] = 0.0f;
            cb->pill2HalfSize[0] = 0.0f;
            cb->pill2HalfSize[1] = 0.0f;
            cb->pill2CornerR = 0.0f;
            cb->pill2Opacity = 0.0f;
            cb->bottomWarp = 0.0f;
            cb->pad2 = 0.0f;
        }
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
    if (m_scissorRS) {
        float pillLeft = (kCanvasLogicalW - pillW) * 0.5f;
        float pad = 8.0f;
        D3D11_RECT glassScissor{};
        glassScissor.left   = std::clamp((int)std::floor((pillLeft - pad) * m_dpiScale), 0, (int)m_canvasPhysW);
        glassScissor.top    = std::clamp((int)std::floor((pillTop - pad) * m_dpiScale), 0, (int)m_canvasPhysH);
        glassScissor.right  = std::clamp((int)std::ceil((pillLeft + pillW + pad) * m_dpiScale), 0, (int)m_canvasPhysW);
        glassScissor.bottom = std::clamp((int)std::ceil((pillTop + pillH + pad) * m_dpiScale), 0, (int)m_canvasPhysH);
        m_d3dContext->RSSetState(m_scissorRS.Get());
        m_d3dContext->RSSetScissorRects(1, &glassScissor);
    }
    m_d3dContext->Draw(3, 0);
    m_d3dContext->RSSetState(nullptr);

    ID3D11ShaderResourceView* nullSRVs[2] = { nullptr, nullptr };
    m_d3dContext->PSSetShaderResources(0, 2, nullSRVs);
    ID3D11RenderTargetView* nullRTV[] = { nullptr };
    m_d3dContext->OMSetRenderTargets(1, nullRTV, nullptr);
}

void PillRenderer::renderResponseAndFloatingGlass(float pillW, float pillH, float cornerR, float opacity, const FollowupGeom& followup) {
    bool isSquashHiding = (m_phase == PillPhase::Hidden && m_liquidSquashHide);
    if ((m_phase != PillPhase::Responding && !isSquashHiding) || opacity <= 0.02f) return;
    if (!m_responseLayerBitmap || !m_responseLayerSRV || !m_psResponseComp || !m_premulBlendState) return;

    float respAlpha = opacity * std::clamp(m_responseFade.value, 0.0f, 1.0f);
    float pillLeft = (kCanvasLogicalW - pillW) * 0.5f;
    float pillTop = kShadowPadLogical + std::max(0.0f, (kInputPillH - pillH) * 0.5f);
    float viewportTop = pillTop + kResponseTopPad;
    float viewportBottom = std::max(viewportTop + 20.0f, pillTop + pillH - kResponseBottomPad);

    // 1. Rebuild & blur offscreen response layer (Markdown + Cards + A2UI) ONLY when dirty!
    //    The animated follow-up command bar & blurry Gemini glow are drawn separately on the backbuffer
    //    so idle Live Mode in Responding phase runs ZERO D2D card redraws and ZERO Gaussian blurs per frame!
    float clipTop = pillTop + 4.0f;
    float clipBot = pillTop + pillH - 4.0f;

    uint64_t imgVer = m_images.readyVersion();
    if (imgVer != m_lastImageReadyVer) {
        m_lastImageReadyVer = imgVer;
        m_responseLayerDirty = true;
    }

    bool geomChanged = (std::fabs(pillW - m_cachedRespPillW) > 0.25f) ||
                       (std::fabs(pillH - m_cachedRespPillH) > 0.25f) ||
                       (std::fabs(m_responseScrollY - m_cachedRespScrollY) > 0.15f);
    bool animCardTick = m_cards.hasAnimatedCard(m_elapsedTime) &&
                        ((m_lastAnimCardRedrawTime < 0.0f) || ((m_elapsedTime - m_lastAnimCardRedrawTime) >= 0.20f));
    bool revealBlurMode = (m_responseReveal < 0.999f);
    bool revealBlurTransition = (revealBlurMode != m_responseRevealBlurActive);
    bool needRedrawLayer = !isSquashHiding && (m_responseLayerDirty || geomChanged || m_isStreaming || animCardTick || revealBlurTransition);

    if (needRedrawLayer) {
        m_responseLayerDirty = false;
        m_responseRevealBlurActive = revealBlurMode;
        m_cachedRespPillW = pillW;
        m_cachedRespPillH = pillH;
        m_cachedRespScrollY = m_responseScrollY;
        if (animCardTick) {
            m_lastAnimCardRedrawTime = m_elapsedTime;
        }

        m_d2dContext->SetTarget(m_responseLayerBitmap.Get());
        m_d2dContext->BeginDraw();
        m_d2dContext->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        {
            m_d2dContext->PushAxisAlignedClip(
                D2D1::RectF(pillLeft + 6.0f, clipTop, pillLeft + pillW - 6.0f, clipBot),
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE
            );
            if (m_boldBrush) m_boldBrush->SetOpacity(1.0f);
            if (m_codeBrush) m_codeBrush->SetOpacity(1.0f);
            if (m_linkBrush) m_linkBrush->SetOpacity(1.0f);
            if (!m_responseDoc.empty()) {
                MarkdownResources mdRes = makeMarkdownResources();
                m_responseDoc.draw(
                    m_d2dContext.Get(),
                    mdRes,
                    pillLeft + kResponseSidePad,
                    viewportTop - m_responseScrollY,
                    clipTop,
                    clipBot,
                    m_elapsedTime
                );
            }
            if (!m_cards.empty()) {
                CardRenderResources cardRes = makeCardResources();
                m_cards.draw(
                    m_d2dContext.Get(),
                    cardRes,
                    pillLeft + kResponseSidePad,
                    viewportTop - m_responseScrollY + cardsSectionOffsetY(),
                    clipTop,
                    clipBot,
                    m_elapsedTime
                );
            }
            if (!m_a2ui.empty()) {
                A2UIResources a2Res = makeA2uiResources();
                m_a2ui.draw(
                    m_d2dContext.Get(),
                    a2Res,
                    pillLeft + kResponseSidePad,
                    viewportTop - m_responseScrollY + a2uiSectionOffsetY(),
                    clipTop,
                    clipBot,
                    m_elapsedTime
                );
            }
            if (m_agyWork.active) {
                drawAgyWorkCard(
                    pillLeft + kResponseSidePad,
                    viewportTop - m_responseScrollY + agyWorkSectionOffsetY(),
                    kResponsePillW - kResponseSidePad * 2.0f,
                    clipTop,
                    clipBot
                );
            }
            if (shouldShowAgyWarmChip()) {
                drawAgyWarmChip(
                    pillLeft + kResponseSidePad,
                    viewportTop - m_responseScrollY + agyWarmChipOffsetY(),
                    kResponsePillW - kResponseSidePad * 2.0f,
                    clipTop,
                    clipBot
                );
            }
            m_d2dContext->PopAxisAlignedClip();
        }
        m_d2dContext->EndDraw();
        m_d2dContext->SetTarget(m_d2dTargetBitmap.Get());

        // 2. Scissored blur of offscreen response layer:
        //    - During top-down reveal: 1/2 -> 1/4 -> 1/2 Kawase + 1.35x Gaussian for lush ~12 DIP defocus
        //    - Steady state: tight 2-pass Gaussian strictly over top/bottom viewport fade strips
        auto blurPassStrips = [&](ID3D11ShaderResourceView* srcSRV, UINT srcW, UINT srcH, BlurTarget& dst, ID3D11PixelShader* ps, float offset,
                                  const D3D11_RECT& sc0, const D3D11_RECT& sc1, bool merged) {
            D3D11_VIEWPORT vp{};
            vp.Width = (float)dst.width;
            vp.Height = (float)dst.height;
            vp.MaxDepth = 1.0f;

            ID3D11RenderTargetView* rtv = dst.rtv.Get();
            m_d3dContext->OMSetRenderTargets(1, &rtv, nullptr);
            m_d3dContext->RSSetViewports(1, &vp);
            m_d3dContext->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            if (m_scissorRS) {
                m_d3dContext->RSSetState(m_scissorRS.Get());
            }

            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(m_d3dContext->Map(m_cbBlur.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                auto* cb = static_cast<BlurCB*>(mapped.pData);
                cb->texelSize[0] = 1.0f / (float)std::max(1u, srcW);
                cb->texelSize[1] = 1.0f / (float)std::max(1u, srcH);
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
            if (m_scissorRS) {
                if (merged) {
                    D3D11_RECT both = { std::min(sc0.left, sc1.left), std::min(sc0.top, sc1.top),
                                        std::max(sc0.right, sc1.right), std::max(sc0.bottom, sc1.bottom) };
                    m_d3dContext->RSSetScissorRects(1, &both);
                    m_d3dContext->Draw(3, 0);
                } else {
                    if (sc0.right > sc0.left && sc0.bottom > sc0.top) {
                        m_d3dContext->RSSetScissorRects(1, &sc0);
                        m_d3dContext->Draw(3, 0);
                    }
                    if (sc1.right > sc1.left && sc1.bottom > sc1.top) {
                        m_d3dContext->RSSetScissorRects(1, &sc1);
                        m_d3dContext->Draw(3, 0);
                    }
                }
                m_d3dContext->RSSetState(nullptr);
            } else {
                m_d3dContext->Draw(3, 0);
            }

            ID3D11ShaderResourceView* nullSRV[] = { nullptr };
            m_d3dContext->PSSetShaderResources(0, 1, nullSRV);
        };

        int hw = (int)m_blurHalf.width;
        int hh = (int)m_blurHalf.height;
        int scL = std::clamp((int)std::floor(pillLeft * m_dpiScale / 2.0f) - 4, 0, hw);
        int scR = std::clamp((int)std::ceil((pillLeft + pillW) * m_dpiScale / 2.0f) + 4, 0, hw);

        int topBandT = (int)std::floor((viewportTop - 13.0f) * m_dpiScale / 2.0f) - 2;
        int topBandB = (int)std::ceil((viewportTop + 2.0f) * m_dpiScale / 2.0f) + 2;
        int botBandT = (int)std::floor((viewportBottom - 2.0f) * m_dpiScale / 2.0f) - 2;
        int botBandB = (int)std::ceil((viewportBottom + 11.0f) * m_dpiScale / 2.0f) + 2;

        if (revealBlurMode && m_psBackdropKawaseDown && m_psBackdropKawaseUp) {
            // Cascading clean margins so m_blurHalf / m_blurQuarter never bleed stale desktop backdrop pixels
            int qw = (int)m_blurQuarter.width;
            int qh = (int)m_blurQuarter.height;
            D3D11_RECT scHalf1 = { std::clamp(scL - 22, 0, hw), std::clamp(topBandT - 22, 0, hh),
                                   std::clamp(scR + 22, 0, hw), std::clamp(botBandB + 22, 0, hh) };
            D3D11_RECT scQuar  = { std::clamp(scL / 2 - 10, 0, qw), std::clamp(topBandT / 2 - 10, 0, qh),
                                   std::clamp((scR + 1) / 2 + 10, 0, qw), std::clamp((botBandB + 1) / 2 + 10, 0, qh) };
            D3D11_RECT scUp    = { std::clamp(scL - 14, 0, hw), std::clamp(topBandT - 14, 0, hh),
                                   std::clamp(scR + 14, 0, hw), std::clamp(botBandB + 14, 0, hh) };
            D3D11_RECT scGausH = { std::clamp(scL - 4,  0, hw), std::clamp(topBandT - 12, 0, hh),
                                   std::clamp(scR + 4,  0, hw), std::clamp(botBandB + 12, 0, hh) };
            D3D11_RECT scGausV = { std::clamp(scL,      0, hw), std::clamp(topBandT - 4,  0, hh),
                                   std::clamp(scR,      0, hw), std::clamp(botBandB + 4,  0, hh) };

            blurPassStrips(m_responseLayerSRV.Get(), m_canvasPhysW, m_canvasPhysH, m_blurHalf, m_psBackdropKawaseDown.Get(), 1.60f, scHalf1, scHalf1, true);
            blurPassStrips(m_blurHalf.srv.Get(), m_blurHalf.width, m_blurHalf.height, m_blurQuarter, m_psBackdropKawaseDown.Get(), 1.60f, scQuar, scQuar, true);
            blurPassStrips(m_blurQuarter.srv.Get(), m_blurQuarter.width, m_blurQuarter.height, m_responseBlurOut, m_psBackdropKawaseUp.Get(), 1.60f, scUp, scUp, true);
            blurPassStrips(m_responseBlurOut.srv.Get(), m_responseBlurOut.width, m_responseBlurOut.height, m_blurHalf, m_psKawaseDown.Get(), 1.35f, scGausH, scGausH, true);
            blurPassStrips(m_blurHalf.srv.Get(), m_blurHalf.width, m_blurHalf.height, m_responseBlurOut, m_psKawaseUp.Get(), 1.35f, scGausV, scGausV, true);
        } else {
            // Pass 1 (H) includes +/-10 half-res vertical margin for Pass 2's 13-tap vertical Gaussian reach
            D3D11_RECT topH = { scL, std::clamp(topBandT - 10, 0, hh), scR, std::clamp(topBandB + 10, 0, hh) };
            D3D11_RECT botH = { scL, std::clamp(botBandT - 10, 0, hh), scR, std::clamp(botBandB + 10, 0, hh) };
            D3D11_RECT topV = { scL, std::clamp(topBandT, 0, hh), scR, std::clamp(topBandB, 0, hh) };
            D3D11_RECT botV = { scL, std::clamp(botBandT, 0, hh), scR, std::clamp(botBandB, 0, hh) };

            blurPassStrips(m_responseLayerSRV.Get(), m_blurHalf.width, m_blurHalf.height, m_blurHalf, m_psKawaseDown.Get(), 1.00f, topH, botH, topH.bottom >= botH.top);
            blurPassStrips(m_blurHalf.srv.Get(), m_blurHalf.width, m_blurHalf.height, m_responseBlurOut, m_psKawaseUp.Get(), 1.00f, topV, botV, topV.bottom >= botV.top);
        }
    }
    // Keep desktop blur clean inside m_blurOut (it wasn't overwritten; only m_blurHalf was used as scratch)

    // 3. Composite feathered response text + floating frosted internal command pill onto backbuffer
    D3D11_VIEWPORT vp{};
    vp.Width = (float)m_canvasPhysW;
    vp.Height = (float)m_canvasPhysH;
    vp.MaxDepth = 1.0f;

    ID3D11RenderTargetView* rtv = m_backbufferRTV.Get();
    m_d3dContext->OMSetRenderTargets(1, &rtv, nullptr);
    m_d3dContext->RSSetViewports(1, &vp);
    m_d3dContext->OMSetBlendState(m_premulBlendState.Get(), nullptr, 0xFFFFFFFF);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(m_d3dContext->Map(m_cbResponseComp.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        auto* cb = static_cast<ResponseCompCB*>(mapped.pData);
        cb->canvasSize[0] = (float)m_canvasPhysW;
        cb->canvasSize[1] = (float)m_canvasPhysH;
        cb->pillCenter[0] = (kCanvasLogicalW * 0.5f) * m_dpiScale;
        cb->pillCenter[1] = (pillTop + pillH * 0.5f) * m_dpiScale;
        cb->pillHalfSize[0] = (pillW * 0.5f) * m_dpiScale;
        cb->pillHalfSize[1] = (pillH * 0.5f) * m_dpiScale;
        cb->cornerRadius = cornerR * m_dpiScale;
        cb->dpiScale = m_dpiScale;
        if (followup.active) {
            cb->pill2Center[0] = followup.centerX * m_dpiScale;
            cb->pill2Center[1] = followup.centerY * m_dpiScale;
            cb->pill2HalfSize[0] = (followup.width * 0.5f) * m_dpiScale;
            cb->pill2HalfSize[1] = (followup.height * 0.5f) * m_dpiScale;
            cb->pill2CornerR = followup.cornerR * m_dpiScale;
            cb->pill2Opacity = followup.opacity * opacity;
            cb->bottomWarp = followup.bottomWarp * m_dpiScale;
        } else {
            cb->pill2Center[0] = 0.0f;
            cb->pill2Center[1] = 0.0f;
            cb->pill2HalfSize[0] = 0.0f;
            cb->pill2HalfSize[1] = 0.0f;
            cb->pill2CornerR = 0.0f;
            cb->pill2Opacity = 0.0f;
            cb->bottomWarp = 0.0f;
        }
        cb->respAlpha = respAlpha;
        cb->viewportTop = viewportTop * m_dpiScale;
        cb->viewportBottom = viewportBottom * m_dpiScale;
        cb->hasBackdrop = m_capture.hasValidFrame() ? 1.0f : 0.0f;
        cb->reveal = evalRevealProgress(m_responseReveal);
        cb->revealSpan = std::clamp(totalResponseDocH(), kResponseMinViewportH, kResponseMaxViewportH) * m_dpiScale;
        cb->pad3[0] = cb->pad3[1] = cb->pad3[2] = 0.0f;
        m_d3dContext->Unmap(m_cbResponseComp.Get(), 0);
    }

    ID3D11Buffer* cbs[] = { m_cbResponseComp.Get() };
    ID3D11SamplerState* samps[] = { m_linearClampSampler.Get() };
    ID3D11ShaderResourceView* srvs[] = { m_blurOut.srv.Get(), m_responseLayerSRV.Get(), m_responseBlurOut.srv.Get() };

    m_d3dContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_d3dContext->IASetInputLayout(nullptr);
    m_d3dContext->VSSetShader(m_vsFullscreen.Get(), nullptr, 0);
    m_d3dContext->PSSetShader(m_psResponseComp.Get(), nullptr, 0);
    m_d3dContext->PSSetConstantBuffers(0, 1, cbs);
    m_d3dContext->PSSetSamplers(0, 1, samps);
    m_d3dContext->PSSetShaderResources(0, 3, srvs);
    if (m_scissorRS) {
        float pad = 6.0f;
        D3D11_RECT rcScissor{};
        rcScissor.left   = std::clamp((int)std::floor((pillLeft - pad) * m_dpiScale), 0, (int)m_canvasPhysW);
        rcScissor.top    = std::clamp((int)std::floor((pillTop - pad) * m_dpiScale), 0, (int)m_canvasPhysH);
        rcScissor.right  = std::clamp((int)std::ceil((pillLeft + pillW + pad) * m_dpiScale), 0, (int)m_canvasPhysW);
        rcScissor.bottom = std::clamp((int)std::ceil((pillTop + pillH + pad) * m_dpiScale), 0, (int)m_canvasPhysH);
        m_d3dContext->RSSetState(m_scissorRS.Get());
        m_d3dContext->RSSetScissorRects(1, &rcScissor);
    }
    m_d3dContext->Draw(3, 0);
    m_d3dContext->RSSetState(nullptr);

    ID3D11ShaderResourceView* nullSRVs[3] = { nullptr, nullptr, nullptr };
    m_d3dContext->PSSetShaderResources(0, 3, nullSRVs);
    m_d3dContext->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    ID3D11RenderTargetView* nullRTV[] = { nullptr };
    m_d3dContext->OMSetRenderTargets(1, nullRTV, nullptr);
}

void PillRenderer::drawGlowingCaret(float cxPos, float centerY, float caretAlpha) {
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
}

void PillRenderer::resetRespondingLiveSprings(bool liveActive) {
    m_respBarShell.snap(liveActive ? 0.0f : 1.0f);
    m_respBarScaleX.snap(liveActive ? 1.14f : 1.0f);
    m_respBarScaleY.snap(liveActive ? 0.28f : 1.0f);
    m_respBarOffsetY.snap(liveActive ? 34.0f : 0.0f);
    m_respBarInner.snap(liveActive ? 0.0f : 1.0f);
    m_respOrbPop.snap(liveActive ? 0.0f : 1.0f);
    m_respGlowSpread.snap(liveActive ? 1.0f : 0.0f);
    m_respGlowHeight.snap(liveActive ? 1.0f : 0.0f);
    m_respHoverGlow.snap(0.0f);
    m_respHoverX.snap(0.0f);
    m_respHintSpring.snap(0.0f);
    m_respTransitionTime = 10.0f;
    m_respRippleAmt = 0.0f;
    m_respRippleX = 0.0f;
    m_hoverBottomGlow = false;
}

void PillRenderer::triggerRespondingLiveAnim(bool enteringLive, float clickNormX) {
    m_respTransitionTime = 0.0f;
    m_hoverBottomGlow = false;
    m_respHoverGlow.target = 0.0f;
    m_respHintSpring.target = 0.0f;

    if (enteringLive) {
        // Liquid melt: brief upward anticipation tick, horizontal stretch + vertical flatten into bottom glow
        m_respBarShell.target = 0.0f;
        m_respBarScaleX.velocity = 1.65f;
        m_respBarScaleX.target = 1.14f;
        m_respBarScaleY.velocity = -2.2f;
        m_respBarScaleY.target = 0.28f;
        m_respBarOffsetY.velocity = -85.0f;
        m_respBarOffsetY.target = 34.0f;
        m_respBarInner.target = 0.0f;
        m_respOrbPop.velocity = -4.2f;
        m_respOrbPop.target = 0.0f;

        // Center-out luminous horizon wave blooms across full bottom + rounded corners
        m_respGlowSpread.target = 1.0f;
        m_respGlowHeight.velocity = 4.6f;
        m_respGlowHeight.target = 1.0f;
        m_respRippleAmt = 1.0f;
        m_respRippleX = clickNormX;
        m_pillH.velocity -= 60.0f;
    } else {
        // Glow condenses inward from tap point and births the glass command bar with squash-and-stretch
        m_respRippleAmt = 0.85f;
        m_respRippleX = clickNormX;
        m_respGlowSpread.target = 0.0f;
        m_respGlowHeight.target = 0.0f;

        m_respBarShell.snap(0.05f);
        m_respBarShell.target = 1.0f;
        m_respBarScaleX.snap(0.74f);
        m_respBarScaleX.velocity = 1.8f;
        m_respBarScaleX.target = 1.0f;
        m_respBarScaleY.snap(0.42f);
        m_respBarScaleY.velocity = 3.2f;
        m_respBarScaleY.target = 1.0f;
        m_respBarOffsetY.snap(30.0f);
        m_respBarOffsetY.velocity = -190.0f;
        m_respBarOffsetY.target = 0.0f;

        // Staggered inner text (+55ms) and playful orb pop (+95ms)
        m_respBarInner.snap(0.0f);
        m_respBarInner.target = 0.0f;
        m_respOrbPop.snap(0.20f);
        m_respOrbPop.target = 0.20f;
        m_pillH.velocity += 75.0f;
    }

    // Clamp or smoothly scroll to keep the bottom region cleanly aligned
    if (!enteringLive) {
        scrollToFollowupBar();
    } else {
        float totalH = totalResponseDocH();
        float viewportH = std::clamp(totalH, kResponseMinViewportH, kResponseMaxViewportH);
        float maxScroll = std::max(0.0f, totalH - viewportH);
        m_responseTargetScrollY = std::clamp(m_responseTargetScrollY, 0.0f, maxScroll);
    }
}

void PillRenderer::toggleLiveMode(float clickNormX) {
    m_liveMode = !m_liveMode;
    m_liveBlend.target = m_liveMode ? 1.0f : 0.0f;
    m_liveTogglePending = true;
    m_liveToggleTarget = m_liveMode;
    if (m_liveMode) {
        m_liveStatusLabel = L"Connecting...";
    }
    m_caretBlinkTime = 0.0f;
    m_frameDirty = true;
    if (m_phase == PillPhase::Responding) {
        m_a2ui.clearFocus();
        triggerRespondingLiveAnim(m_liveMode, clickNormX);
    }
}

void PillRenderer::onLiveStatus(const std::string& status) {
    if (status == "connecting") {
        if (m_liveMode) {
            m_liveStatusLabel = L"Connecting...";
            m_frameDirty = true;
        }
    } else if (status == "listening") {
        if (m_liveMode) {
            m_liveStatusLabel = L"Listening";
            m_frameDirty = true;
        }
    } else if (status == "stopped" || status == "error") {
        bool wasLive = m_liveMode;
        m_liveMode = false;
        m_liveBlend.target = 0.0f;
        m_hoverLiveBtn = false;
        m_hoverBottomGlow = false;
        m_liveStatusLabel = L"Connecting...";
        m_liveUserTarget = 0.0f;
        m_liveAiTarget = 0.0f;
        if (wasLive && m_phase == PillPhase::Responding) {
            triggerRespondingLiveAnim(false, 0.0f);
        }
        m_frameDirty = true;
    }
}

void PillRenderer::setLiveAudioLevels(float userLevel, float aiLevel) {
    m_liveUserTarget = std::clamp(userLevel, 0.0f, 1.0f);
    m_liveAiTarget = std::clamp(aiLevel, 0.0f, 1.0f);
}

bool PillRenderer::consumeLiveToggle(bool& outWantLive) {
    if (!m_liveTogglePending) return false;
    m_liveTogglePending = false;
    outWantLive = m_liveToggleTarget;
    return true;
}

void PillRenderer::returnToListeningPill() {
    if (m_phase == PillPhase::Hidden) return;
    m_phase = PillPhase::Input;
    m_inputText.clear();
    m_caretPos = 0;
    m_selectAll = false;
    m_inputScrollY = 0.0f;
    m_inputContentH = 24.0f;
    m_hoverFollowupZone = false;
    m_hoverLiveBtn = false;
    m_followupTypingOpen = false;
    m_followupDeploy.snap(0.0f);
    m_responseRawW.clear();
    m_responseDoc.clear();
    m_cards.clear();
    m_a2ui.clear();
    resetResponseScroll();
    m_isStreaming = false;
    m_polishingResponse = false;
    m_responseReadyToReveal = false;
    m_responseDocDirty = false;
    m_polishRotateTimer = 0.0f;
    m_codeCopiedUntilTime = -1.0f;
    m_frameDirty = true;
    m_activeConnector.clear();
    m_iconMorph = 0.0f;

    // Keep Live Mode active and spring smoothly back to the compact Listening pill
    m_liveMode = true;
    m_liveBlend.target = 1.0f;
    m_liveStatusLabel = L"Listening";
    m_pillW.target = kInputLivePillW;
    m_pillH.target = kInputPillH;
    m_cornerR.target = kInputCornerR;
    m_thinkingBlend.target = 0.0f;
    m_responseFade.target = 0.0f;
    rebuildInputLayout();
}

bool PillRenderer::hitTestCmdActionBtn(float cx, float cy, float barLeft, float barTop, float barW, float barH) const {
    float btnR = std::min(19.0f, barH * 0.5f - 6.0f);
    float btnCX = barLeft + barW - barH * 0.5f;
    float btnCY = barTop + barH * 0.5f;
    float dx = cx - btnCX;
    float dy = cy - btnCY;
    float hitR = btnR + 5.0f;
    return (dx * dx + dy * dy) <= (hitR * hitR);
}

bool PillRenderer::hitTestBottomGlowZone(float cx, float cy, float pillLeft, float pillTop, float pillW, float pillH) const {
    constexpr float kBottomGlowHitH = 62.0f;
    float zoneTop = std::max(pillTop + 20.0f, pillTop + pillH - kBottomGlowHitH);
    return (cx >= pillLeft && cx <= pillLeft + pillW &&
            cy >= zoneTop  && cy <= pillTop + pillH);
}

void PillRenderer::drawLiveWaveformIcon(float cx, float cy, float scale, float alpha) {
    if (alpha <= 0.01f) return;
    // Matches the 3 vertical waveform bars + top-right 4-point sparkle reference icon
    m_brush->SetColor(D2D1::ColorF(0.08f, 0.09f, 0.11f, alpha));
    float bw = 2.0f * scale;
    float br = bw * 0.5f;

    auto drawBar = [&](float ox, float halfH) {
        float x = cx + ox * scale;
        float h = halfH * scale;
        m_d2dContext->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(x - br, cy - h, x + br, cy + h), br, br),
            m_brush.Get()
        );
    };

    // Left (medium), center (tall), right (short)
    drawBar(-5.2f, 4.0f);
    drawBar(-1.2f, 6.2f);
    drawBar(2.8f, 2.8f);

    // Small 4-point sparkle in top-right (reuses cached unit star geometry — zero per-frame allocation)
    if (!m_unitStarGeom && m_d2dFactory) {
        ComPtr<ID2D1PathGeometry> starGeom;
        if (SUCCEEDED(m_d2dFactory->CreatePathGeometry(&starGeom))) {
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(starGeom->Open(&sink))) {
                constexpr float inner = 0.28f;
                sink->BeginFigure(D2D1::Point2F(0.0f, -1.0f), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(inner, -inner), D2D1::Point2F(1.0f, 0.0f)));
                sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(inner, inner), D2D1::Point2F(0.0f, 1.0f)));
                sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(-inner, inner), D2D1::Point2F(-1.0f, 0.0f)));
                sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(-inner, -inner), D2D1::Point2F(0.0f, -1.0f)));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                m_unitStarGeom = starGeom;
            }
        }
    }
    if (m_unitStarGeom) {
        float sx = cx + 5.8f * scale;
        float sy = cy - 4.8f * scale;
        float sr = 3.8f * scale;
        D2D1_MATRIX_3X2_F prevTransform;
        m_d2dContext->GetTransform(&prevTransform);
        m_d2dContext->SetTransform(
            D2D1::Matrix3x2F::Scale(sr, sr) * D2D1::Matrix3x2F::Translation(sx, sy) * prevTransform
        );
        m_d2dContext->FillGeometry(m_unitStarGeom.Get(), m_brush.Get());
        m_d2dContext->SetTransform(prevTransform);
    }
}

void PillRenderer::drawKeyboardIcon(float cx, float cy, float scale, float alpha) {
    if (alpha <= 0.01f) return;
    m_brush->SetColor(D2D1::ColorF(0.95f, 0.97f, 1.0f, alpha));
    float hw = 8.4f * scale;
    float hh = 5.6f * scale;
    m_d2dContext->DrawRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(cx - hw, cy - hh, cx + hw, cy + hh), 2.0f * scale, 2.0f * scale),
        m_brush.Get(),
        1.4f * scale
    );
    // Top row keys
    float dotR = 0.85f * scale;
    for (int i = -1; i <= 1; ++i) {
        m_d2dContext->FillEllipse(
            D2D1::Ellipse(D2D1::Point2F(cx + i * 3.6f * scale, cy - 1.9f * scale), dotR, dotR),
            m_brush.Get()
        );
    }
    // Spacebar
    m_d2dContext->FillRoundedRectangle(
        D2D1::RoundedRect(
            D2D1::RectF(cx - 4.4f * scale, cy + 1.5f * scale, cx + 4.4f * scale, cy + 3.0f * scale),
            0.75f * scale, 0.75f * scale
        ),
        m_brush.Get()
    );
}

void PillRenderer::drawCmdActionButton(float barLeft, float barTop, float barW, float barH, float alpha, bool hover) {
    if (alpha <= 0.01f) return;
    float btnR = std::min(19.0f, barH * 0.5f - 6.0f);
    float btnCX = barLeft + barW - barH * 0.5f;
    float btnCY = barTop + barH * 0.5f;
    float liveAmt = std::clamp(m_liveBlend.value, 0.0f, 1.0f);
    float iconScale = btnR / 19.0f;

    // 1. Live mode (light frosted circle + dark waveform/sparkle icon)
    float liveBtnAlpha = alpha * (1.0f - liveAmt);
    if (liveBtnAlpha > 0.01f) {
        float bgA = hover ? 0.96f : 0.86f;
        m_brush->SetColor(D2D1::ColorF(0.92f, 0.93f, 0.95f, bgA * liveBtnAlpha));
        m_d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(btnCX, btnCY), btnR, btnR), m_brush.Get());
        float s = (0.85f + 0.15f * (1.0f - liveAmt)) * iconScale;
        drawLiveWaveformIcon(btnCX, btnCY, s, liveBtnAlpha);
    }

    // 2. Keyboard button (subtle glass circle + crisp white keyboard icon)
    float kbBtnAlpha = alpha * liveAmt;
    if (kbBtnAlpha > 0.01f) {
        float bgA = hover ? 0.28f : 0.16f;
        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, bgA * kbBtnAlpha));
        m_d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(btnCX, btnCY), btnR, btnR), m_brush.Get());
        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (hover ? 0.42f : 0.26f) * kbBtnAlpha));
        m_d2dContext->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(btnCX, btnCY), btnR, btnR), m_brush.Get(), 1.0f);
        float s = (0.85f + 0.15f * liveAmt) * iconScale;
        drawKeyboardIcon(btnCX, btnCY, s, kbBtnAlpha);
    }
}

void PillRenderer::drawRespondingLiveOrbButton(float barLeft, float barTop, float barW, float barH, float alpha, bool hover, float orbScale) {
    if (alpha <= 0.01f || orbScale <= 0.02f) return;
    float baseR = std::min(19.0f, barH * 0.5f - 6.0f);
    float btnCX = barLeft + barW - barH * 0.5f;
    float btnCY = barTop + barH * 0.5f;
    float effScale = orbScale * (hover ? 1.07f : 1.0f);
    float r = baseR * effScale;
    float bgA = hover ? 0.98f : 0.89f;
    m_brush->SetColor(D2D1::ColorF(0.93f, 0.94f, 0.96f, bgA * alpha));
    m_d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(btnCX, btnCY), r, r), m_brush.Get());
    drawLiveWaveformIcon(btnCX, btnCY, (baseR / 19.0f) * effScale, alpha);
}

void PillRenderer::drawBottomGlowHoverHint(float pillLeft, float pillTop, float pillW, float pillH, float respAlpha) {
    float hs = std::clamp(m_respHintSpring.value, 0.0f, 1.18f);
    float hintAlpha = std::clamp(hs, 0.0f, 1.0f) * respAlpha;
    if (hintAlpha <= 0.015f || !m_a2uiCaptionFormat) return;

    float scale = 0.92f + 0.08f * hs;
    float hintW = 122.0f;
    float hintH = 26.0f;
    float hintCX = pillLeft + pillW * 0.5f;
    float hintCY = pillTop + pillH - 22.0f + (1.0f - hs) * 9.0f;

    D2D1_MATRIX_3X2_F prevTransform;
    m_d2dContext->GetTransform(&prevTransform);
    m_d2dContext->SetTransform(
        D2D1::Matrix3x2F::Translation(-hintCX, -hintCY) *
        D2D1::Matrix3x2F::Scale(scale, scale) *
        D2D1::Matrix3x2F::Translation(hintCX, hintCY) *
        prevTransform
    );

    float l = hintCX - hintW * 0.5f;
    float t = hintCY - hintH * 0.5f;
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(l, t, l + hintW, t + hintH), hintH * 0.5f, hintH * 0.5f);
    m_brush->SetColor(D2D1::ColorF(0.05f, 0.07f, 0.14f, 0.44f * hintAlpha));
    m_d2dContext->FillRoundedRectangle(rr, m_brush.Get());
    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.22f * hintAlpha));
    m_d2dContext->DrawRoundedRectangle(rr, m_brush.Get(), 1.0f);

    drawKeyboardIcon(l + 20.0f, hintCY, 0.68f, 0.92f * hintAlpha);

    const wchar_t* label = L"Click to type";
    m_brush->SetColor(D2D1::ColorF(0.96f, 0.98f, 1.0f, 0.92f * hintAlpha));
    m_d2dContext->DrawText(
        label,
        (UINT32)std::wcslen(label),
        m_a2uiCaptionFormat.Get(),
        D2D1::RectF(l + 34.0f, hintCY - 8.5f, l + hintW - 8.0f, hintCY + 9.5f),
        m_brush.Get(),
        D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT
    );

    m_d2dContext->SetTransform(prevTransform);
}

void PillRenderer::renderLiveGlowPass(
    ID3D11RenderTargetView* targetRTV,
    float left,
    float top,
    float w,
    float h,
    float cornerR,
    float alpha,
    float clipTop,
    float clipBot,
    float glowBandH,
    float spread,
    float heightBoost,
    float hoverAmt,
    float hoverXNorm,
    float rippleAmt,
    float rippleXNorm
) {
    if (!targetRTV || !m_psLiveGlow || !m_cbLiveGlow || !m_premulBlendState) return;
    if ((alpha <= 0.005f && rippleAmt <= 0.005f) || w < 10.0f || h < 10.0f) return;

    float bandH = (glowBandH > 1.0f) ? glowBandH : h;

    D3D11_VIEWPORT vp{};
    vp.Width = (float)m_canvasPhysW;
    vp.Height = (float)m_canvasPhysH;
    vp.MaxDepth = 1.0f;

    m_d3dContext->OMSetRenderTargets(1, &targetRTV, nullptr);
    m_d3dContext->RSSetViewports(1, &vp);
    m_d3dContext->OMSetBlendState(m_premulBlendState.Get(), nullptr, 0xFFFFFFFF);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(m_d3dContext->Map(m_cbLiveGlow.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        auto* cb = static_cast<LiveGlowCB*>(mapped.pData);
        cb->canvasSize[0] = (float)m_canvasPhysW;
        cb->canvasSize[1] = (float)m_canvasPhysH;
        cb->pillCenter[0] = (left + w * 0.5f) * m_dpiScale;
        cb->pillCenter[1] = (top + h * 0.5f) * m_dpiScale;
        cb->pillHalfSize[0] = (w * 0.5f) * m_dpiScale;
        cb->pillHalfSize[1] = (h * 0.5f) * m_dpiScale;
        cb->cornerR = cornerR * m_dpiScale;
        cb->dpiScale = m_dpiScale;
        cb->time = m_elapsedTime;
        cb->alpha = std::clamp(alpha, 0.0f, 1.0f);
        cb->userLevel = m_liveUserLevel;
        cb->aiLevel = m_liveAiLevel;
        cb->clipTop = clipTop * m_dpiScale;
        cb->clipBot = clipBot * m_dpiScale;
        cb->spread = spread;
        cb->heightBoost = heightBoost;
        cb->glowBandH = bandH * m_dpiScale;
        cb->hoverAmt = hoverAmt;
        cb->hoverXNorm = hoverXNorm;
        cb->rippleAmt = rippleAmt;
        cb->rippleXNorm = rippleXNorm;
        cb->pad3[0] = cb->pad3[1] = cb->pad3[2] = 0.0f;
        m_d3dContext->Unmap(m_cbLiveGlow.Get(), 0);
    }

    ID3D11Buffer* cbs[] = { m_cbLiveGlow.Get() };
    m_d3dContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_d3dContext->IASetInputLayout(nullptr);
    m_d3dContext->VSSetShader(m_vsFullscreen.Get(), nullptr, 0);
    m_d3dContext->PSSetShader(m_psLiveGlow.Get(), nullptr, 0);
    m_d3dContext->PSSetConstantBuffers(0, 1, cbs);
    if (m_scissorRS) {
        float pad = 4.0f;
        float glowTop = (glowBandH > 1.0f)
            ? std::max(top - pad, (top + h) - (bandH * std::max(1.0f, heightBoost) + 24.0f))
            : (top - pad);
        float effTop = std::max(glowTop, clipTop - 1.0f);
        float effBot = std::min(top + h + pad, clipBot + 1.0f);
        D3D11_RECT glowScissor{};
        glowScissor.left   = std::clamp((int)std::floor((left - pad) * m_dpiScale), 0, (int)m_canvasPhysW);
        glowScissor.top    = std::clamp((int)std::floor(effTop * m_dpiScale), 0, (int)m_canvasPhysH);
        glowScissor.right  = std::clamp((int)std::ceil((left + w + pad) * m_dpiScale), 0, (int)m_canvasPhysW);
        glowScissor.bottom = std::clamp((int)std::ceil(effBot * m_dpiScale), 0, (int)m_canvasPhysH);
        if (glowScissor.right > glowScissor.left && glowScissor.bottom > glowScissor.top) {
            m_d3dContext->RSSetState(m_scissorRS.Get());
            m_d3dContext->RSSetScissorRects(1, &glowScissor);
            m_d3dContext->Draw(3, 0);
            m_d3dContext->RSSetState(nullptr);
        }
    } else {
        m_d3dContext->Draw(3, 0);
    }

    m_d3dContext->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    ID3D11RenderTargetView* nullRTV[] = { nullptr };
    m_d3dContext->OMSetRenderTargets(1, nullRTV, nullptr);
}

void PillRenderer::drawListeningLabel(float leftX, float centerY, float alpha) {
    if (alpha <= 0.01f) return;
    const std::wstring& label = m_liveStatusLabel.empty() ? std::wstring(L"Listening") : m_liveStatusLabel;
    m_brush->SetColor(D2D1::ColorF(0.96f, 0.98f, 1.0f, 0.92f * alpha));
    m_d2dContext->DrawText(
        label.c_str(),
        (UINT32)label.size(),
        m_inputFormat.Get(),
        D2D1::RectF(leftX, centerY - 22.0f, leftX + 185.0f, centerY + 22.0f),
        m_brush.Get(),
        D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT
    );
}

void PillRenderer::drawInputBar(float barLeft, float barTop, float barW, float barH, const wchar_t* placeholder, float a, bool animateCaret) {
    if (a <= 0.01f) return;

    float centerY = barTop + barH * 0.5f;

    float textLeft = barLeft + 32.0f;
    float btnR = std::min(19.0f, barH * 0.5f - 6.0f);
    float textRight = barLeft + barW - (barH * 0.5f + btnR + 12.0f);

    // Allow caret glow to breathe slightly left of textLeft without clipping
    m_d2dContext->PushAxisAlignedClip(
        D2D1::RectF(textLeft - 16.0f, barTop + 6.0f, textRight, barTop + barH - 6.0f),
        D2D1_ANTIALIAS_MODE_PER_PRIMITIVE
    );

    if (m_inputText.empty()) {
        // Soft Apple neutral-gray placeholder (vertically centered inside barH)
        m_brush->SetColor(D2D1::ColorF(0.86f, 0.87f, 0.90f, 0.54f * a));
        m_d2dContext->DrawText(
            placeholder,
            (UINT32)std::wcslen(placeholder),
            m_inputFormat.Get(),
            D2D1::RectF(textLeft + 2.0f, barTop, textRight, barTop + barH),
            m_brush.Get(),
            D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT
        );

        // Signature glowing Apple caret right at the start of placeholder
        // (Steady soft glow when reading a finished response so idle responses render at 0 FPS)
        float caretAlpha = animateCaret
            ? ((0.55f + 0.45f * std::cos(m_caretBlinkTime * 4.8f)) * a)
            : (0.72f * a);
        drawGlowingCaret(textLeft - 0.5f, centerY, caretAlpha);
    } else if (m_inputLayout) {
        float innerH = std::max(24.0f, barH - 28.0f);
        bool scrolling = (m_inputContentH > innerH);

        if (!scrolling) {
            m_inputScrollY = 0.0f;
            m_inputLayout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_inputLayout->SetMaxHeight(barH);
        } else {
            m_inputLayout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
            m_inputLayout->SetMaxHeight(m_inputContentH + 40.0f);
        }

        // Compute caret (x, y) for multiline layout
        FLOAT caretX = 0.0f, caretY = 0.0f;
        DWRITE_HIT_TEST_METRICS htm{};
        if (m_caretPos == 0 || m_caretPos < m_inputText.size() || m_inputText[m_caretPos - 1] == L'\n') {
            m_inputLayout->HitTestTextPosition((UINT32)m_caretPos, FALSE, &caretX, &caretY, &htm);
        } else {
            m_inputLayout->HitTestTextPosition((UINT32)(m_caretPos - 1), TRUE, &caretX, &caretY, &htm);
        }
        float lineH = (htm.height > 4.0f) ? htm.height : 23.0f;

        float textTop = barTop;
        if (scrolling) {
            if (caretY + lineH - m_inputScrollY > innerH) {
                m_inputScrollY = (caretY + lineH) - innerH;
            } else if (caretY - m_inputScrollY < 0.0f) {
                m_inputScrollY = std::max(0.0f, caretY);
            }
            m_inputScrollY = std::clamp(m_inputScrollY, 0.0f, std::max(0.0f, m_inputContentH - innerH));
            textTop = barTop + 14.0f - m_inputScrollY;
        }

        if (m_selectAll) {
            UINT32 actualCount = 0;
            m_inputLayout->HitTestTextRange(0, (UINT32)m_inputText.size(), 0.0f, 0.0f, nullptr, 0, &actualCount);
            if (actualCount > 0) {
                std::vector<DWRITE_HIT_TEST_METRICS> boxes(actualCount);
                if (SUCCEEDED(m_inputLayout->HitTestTextRange(0, (UINT32)m_inputText.size(), 0.0f, 0.0f, boxes.data(), actualCount, &actualCount))) {
                    m_brush->SetColor(D2D1::ColorF(0.45f, 0.75f, 1.0f, 0.28f * a));
                    for (UINT32 bi = 0; bi < actualCount; ++bi) {
                        const auto& b = boxes[bi];
                        m_d2dContext->FillRoundedRectangle(
                            D2D1::RoundedRect(
                                D2D1::RectF(textLeft + b.left, textTop + b.top,
                                            textLeft + b.left + std::max(6.0f, b.width), textTop + b.top + b.height),
                                4.0f, 4.0f),
                            m_brush.Get()
                        );
                    }
                }
            }
        }

        m_brush->SetColor(D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.96f * a));
        m_d2dContext->DrawTextLayout(
            D2D1::Point2F(textLeft, textTop),
            m_inputLayout.Get(),
            m_brush.Get(),
            D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT
        );

        float caretAlpha = (m_caretBlinkTime < 0.45f)
            ? a
            : ((0.55f + 0.45f * std::cos((m_caretBlinkTime - 0.45f) * 5.2f)) * a);
        drawGlowingCaret(textLeft + caretX, textTop + caretY + lineH * 0.5f, caretAlpha);
    }

    m_d2dContext->PopAxisAlignedClip();
}

void PillRenderer::renderUiOverlay(float pillW, float pillH, float cornerR, float opacity, const FollowupGeom& /*followup*/) {
    if (opacity <= 0.02f) return;

    m_d2dContext->BeginDraw();

    float pillLeft = (kCanvasLogicalW - pillW) * 0.5f;
    float pillTop = kShadowPadLogical + std::max(0.0f, (kInputPillH - pillH) * 0.5f);

    // Clip all UI elements strictly inside the primary glass pill rounded rect (cached geometry)
    float clipL = pillLeft + 1.0f;
    float clipT = pillTop + 1.0f;
    float clipW = std::max(0.0f, pillW - 2.0f);
    float clipH = std::max(0.0f, pillH - 2.0f);
    float clipR = std::max(0.0f, cornerR - 1.0f);
    if (!m_pillClipGeom ||
        std::fabs(clipL - m_cachedClipLeft) > 0.1f ||
        std::fabs(clipT - m_cachedClipTop)  > 0.1f ||
        std::fabs(clipW - m_cachedClipW)    > 0.1f ||
        std::fabs(clipH - m_cachedClipH)    > 0.1f ||
        std::fabs(clipR - m_cachedClipR)    > 0.1f) {
        m_pillClipGeom.Reset();
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
            D2D1::RectF(clipL, clipT, clipL + clipW, clipT + clipH),
            clipR,
            clipR
        );
        if (SUCCEEDED(m_d2dFactory->CreateRoundedRectangleGeometry(rr, &m_pillClipGeom))) {
            m_cachedClipLeft = clipL;
            m_cachedClipTop = clipT;
            m_cachedClipW = clipW;
            m_cachedClipH = clipH;
            m_cachedClipR = clipR;
        }
    }
    if (m_pillClipGeom) {
        m_d2dContext->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), m_pillClipGeom.Get()), nullptr);
    }

    // -------------------------------------------------------------------------
    // 1. INPUT PHASE ("Ask Aiden" <-> compact "Listening" Live mode)
    // -------------------------------------------------------------------------
    if (m_phase == PillPhase::Input) {
        float inputReveal = std::clamp((pillW - 140.0f) / 140.0f, 0.0f, 1.0f);
        float liveAmt = std::clamp(m_liveBlend.value, 0.0f, 1.0f);
        float typingAlpha = opacity * inputReveal * std::clamp(1.0f - liveAmt * 1.3f, 0.0f, 1.0f);
        float listenAlpha = opacity * inputReveal * std::clamp((liveAmt - 0.15f) / 0.85f, 0.0f, 1.0f);

        if (typingAlpha > 0.01f) {
            drawInputBar(pillLeft, pillTop, pillW, pillH, L"Ask Aiden", typingAlpha, true);
        }
        if (listenAlpha > 0.01f) {
            drawListeningLabel(pillLeft + 30.0f, pillTop + pillH * 0.5f, listenAlpha);
        }
        drawCmdActionButton(pillLeft, pillTop, pillW, pillH, opacity * inputReveal, m_hoverLiveBtn);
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
    // 3. RESPONDING PHASE (Bouncy Apple Liquid Glass follow-up bar + Live hover hint)
    // -------------------------------------------------------------------------
    if (m_phase == PillPhase::Responding) {
        float respAlpha = opacity * std::clamp(m_responseFade.value, 0.0f, 1.0f);
        if (respAlpha > 0.02f) {
            float viewportTop = pillTop + kResponseTopPad;
            float clipTop = pillTop + 4.0f;
            float clipBot = pillTop + pillH - 4.0f;

            // 3a. Follow-up command bar (melts away on Live enter; springs back up on bottom glow click)
            float sh = std::clamp(m_respBarShell.value, 0.0f, 1.15f);
            float shellAlpha = std::clamp((sh - 0.08f) / 0.78f, 0.0f, 1.0f);
            if (shellAlpha > 0.01f) {
                float barW = std::min(kFollowupPillW, std::max(120.0f, pillW - kResponseSidePad * 2.0f));
                float barH = targetFollowupPillH();
                float barR = std::min(barH * 0.5f, 25.0f);
                float barLeft = pillLeft + (pillW - barW) * 0.5f;
                float barTop = viewportTop - m_responseScrollY + followupSectionOffsetY();
                float barAlpha = respAlpha * shellAlpha;

                if (m_responseReveal < 0.999f) {
                    float easedReveal = evalRevealProgress(m_responseReveal);
                    float spanH = std::max(1.0f, std::clamp(totalResponseDocH(), kResponseMinViewportH, kResponseMaxViewportH));
                    float barNorm = std::clamp(((barTop + barH * 0.5f) - viewportTop) / spanH, 0.0f, 1.0f);
                    float head = -0.28f + easedReveal * 1.80f;
                    float barReveal = 1.0f - smoothstep01(head - 0.28f, head + 0.04f, barNorm);
                    float barSharp  = 1.0f - smoothstep01(head - 0.46f, head - 0.04f, barNorm);
                    barTop += (1.0f - barSharp) * 15.0f;
                    barAlpha *= barReveal;
                }

                float sx = std::clamp(m_respBarScaleX.value, 0.50f, 1.30f);
                float sy = std::clamp(m_respBarScaleY.value, 0.20f, 1.25f);
                float offsetY = m_respBarOffsetY.value;

                if (barAlpha > 0.01f && (barTop + offsetY) < clipBot + 36.0f && (barTop + offsetY + barH) > clipTop - 24.0f) {
                    m_d2dContext->PushAxisAlignedClip(
                        D2D1::RectF(pillLeft + 6.0f, clipTop, pillLeft + pillW - 6.0f, clipBot),
                        D2D1_ANTIALIAS_MODE_PER_PRIMITIVE
                    );

                    float pivotX = barLeft + barW * 0.5f;
                    float pivotY = barTop + barH * 0.75f;
                    D2D1_MATRIX_3X2_F prevTransform;
                    m_d2dContext->GetTransform(&prevTransform);
                    m_d2dContext->SetTransform(
                        D2D1::Matrix3x2F::Translation(-pivotX, -pivotY) *
                        D2D1::Matrix3x2F::Scale(sx, sy) *
                        D2D1::Matrix3x2F::Translation(pivotX, pivotY + offsetY) *
                        prevTransform
                    );

                    D2D1_ROUNDED_RECT barRR = D2D1::RoundedRect(
                        D2D1::RectF(barLeft, barTop, barLeft + barW, barTop + barH),
                        barR, barR
                    );
                    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.072f * barAlpha));
                    m_d2dContext->FillRoundedRectangle(barRR, m_brush.Get());
                    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.155f * barAlpha));
                    m_d2dContext->DrawRoundedRectangle(barRR, m_brush.Get(), 1.0f);

                    // Staggered inner input text + caret
                    float inn = std::clamp(m_respBarInner.value, 0.0f, 1.1f);
                    float innAlpha = std::clamp(inn, 0.0f, 1.0f) * barAlpha;
                    if (innAlpha > 0.01f) {
                        bool animateFollowupCaret = (!m_inputText.empty() || m_followupTypingOpen);
                        float innY = (1.0f - std::min(1.0f, inn)) * 7.0f;
                        drawInputBar(barLeft, barTop + innY, barW, barH, L"Ask a follow-up...", innAlpha, animateFollowupCaret);
                    }

                    // Staggered bouncy white Live waveform orb
                    float orbS = std::clamp(m_respOrbPop.value, 0.0f, 1.25f);
                    float orbA = std::clamp(orbS * 1.2f, 0.0f, 1.0f) * barAlpha;
                    if (orbA > 0.01f) {
                        drawRespondingLiveOrbButton(barLeft, barTop, barW, barH, orbA, m_hoverLiveBtn && !m_liveMode, orbS);
                    }

                    m_d2dContext->SetTransform(prevTransform);
                    m_d2dContext->PopAxisAlignedClip();
                }
            }

            // 3b. Whisper-quiet hover-only "Click to type" pill over the full-bottom Live glow
            if (m_respHintSpring.value > 0.015f) {
                drawBottomGlowHoverHint(pillLeft, pillTop, pillW, pillH, respAlpha);
            }
        }
    }
    if (m_pillClipGeom) {
        m_d2dContext->PopLayer();
    }

    m_d2dContext->EndDraw();
}

void PillRenderer::onAsyncImageReady() {
    m_responseLayerDirty = true;
    m_frameDirty = true;
}

bool PillRenderer::isCaretAnimating() const {
    if (!m_windowShown || m_liveMode) return false;
    if (m_phase == PillPhase::Input) {
        return true;
    }
    if (m_phase == PillPhase::Responding) {
        if (m_inputText.empty() && !m_followupTypingOpen) {
            return false;
        }
        float pillH = m_pillH.value;
        float pillTop = kShadowPadLogical + std::max(0.0f, (kInputPillH - pillH) * 0.5f);
        float viewportTop = pillTop + kResponseTopPad;
        float clipTop = pillTop + 4.0f;
        float clipBot = pillTop + pillH - 4.0f;
        float barH = targetFollowupPillH();
        float barTop = viewportTop - m_responseScrollY + followupSectionOffsetY();
        return (barTop < clipBot + 16.0f && (barTop + barH) > clipTop - 16.0f);
    }
    return false;
}

bool PillRenderer::hasActiveMotionOrPhase() const {
    if (m_phase == PillPhase::Hidden) return m_windowShown;
    if (m_phase == PillPhase::Thinking) return true;
    if (m_phase == PillPhase::Responding && m_responseReveal < 0.999f) return true;
    if (m_liveMode || m_liveBlend.value > 0.01f || m_liveUserLevel > 0.002f || m_liveAiLevel > 0.002f) return true;
    if (m_isStreaming || m_polishingResponse) return true;

    if (!m_pillW.isSettled() || !m_pillH.isSettled() || !m_cornerR.isSettled() ||
        !m_opacity.isSettled() || !m_thinkingBlend.isSettled() || !m_responseFade.isSettled() ||
        !m_liveBlend.isSettled() || !m_scrollOverscroll.isSettled() ||
        !m_respBarShell.isSettled() || !m_respBarScaleX.isSettled() || !m_respBarScaleY.isSettled() ||
        !m_respBarOffsetY.isSettled() || !m_respBarInner.isSettled() || !m_respOrbPop.isSettled() ||
        !m_respGlowSpread.isSettled() || !m_respGlowHeight.isSettled() ||
        !m_respHoverGlow.isSettled() || !m_respHoverX.isSettled() || !m_respHintSpring.isSettled() ||
        m_respRippleAmt > 0.005f) {
        return true;
    }

    if (std::fabs(m_responseTargetScrollY - m_responseBaseScrollY) > 0.2f) return true;
    if (m_statusFade < 0.999f) return true;
    return false;
}

bool PillRenderer::needsContinuousRender() const {
    if (!isAnimating()) return false;
    if (m_frameDirty || m_backdropDirty || m_positionDirty || !m_capture.hasValidFrame()) return true;
    if (m_images.readyVersion() != m_lastImageReadyVer) return true;
    if (hasActiveMotionOrPhase()) return true;
    // On <=65 Hz monitors, lock active moving-background bursts directly to VSync for jitter-free 60.0 Hz;
    // on 120/144/240 Hz monitors, idleWaitTimeoutMs() caps moving-background bursts at ~60 Hz.
    if (m_elapsedTime < m_backdropBurstUntil && m_monitorRefreshHz <= 65) return true;
    return false;
}

DWORD PillRenderer::idleWaitTimeoutMs() const {
    if (!isAnimating()) {
        return 0;
    }
    if (m_frameDirty || m_backdropDirty || m_positionDirty || !m_capture.hasValidFrame() ||
        m_images.readyVersion() != m_lastImageReadyVer || hasActiveMotionOrPhase()) {
        return 0;
    }
    // Active motion behind glass: wake at ~60 Hz (caps 120/144/240 Hz displays to 60 Hz for frosted backdrop)
    if (m_elapsedTime < m_backdropBurstUntil) {
        return 12;
    }
    // Static view: ~30 Hz lightweight DXGI AcquireNextFrame(0) poll (~5 us CPU, 0% GPU when nothing behind pill moves;
    // jumps straight to 60 Hz on first dirty hit behind the glass, while caret ticks at ~20 Hz when animating)
    return 33;
}

bool PillRenderer::tickAndRender(bool* outPresented) {
    if (outPresented) *outPresented = false;
    if (!isAnimating()) {
        return false;
    }

    LARGE_INTEGER nowQpc{};
    QueryPerformanceCounter(&nowQpc);
    float rawDt = (float)(nowQpc.QuadPart - m_lastFrameQpc.QuadPart) / (float)m_qpcFreq.QuadPart;
    m_lastFrameQpc = nowQpc;
    float wallDt = std::clamp(rawDt, 0.0005f, 1.0f);
    float simDt  = std::clamp(rawDt, 0.001f, 0.033f);

    bool pillActive = (m_windowShown || m_phase != PillPhase::Hidden);
    if (!pillActive) {
        m_capture.release();
        return false;
    }

    m_elapsedTime += wallDt;
    m_caretBlinkTime += wallDt;

    bool activeMotion = hasActiveMotionOrPhase();

    // Buffered polish phase: rotate dynamic polish tags every 3s while streaming + cards load,
    // then wait for >=300ms total polish dwell & >=75ms post-stream-end so ui_card/a2ui_surface arrive together.
    if (m_phase == PillPhase::Thinking && m_polishingResponse) {
        if (!m_responseReadyToReveal) {
            m_polishRotateTimer += wallDt;
            if (m_polishRotateTimer >= 3.0f) {
                m_polishRotateTimer = 0.0f;
                updateStatusTag(pickNextPolishTag(), "");
            }
        } else {
            bool minDwellMet = (m_elapsedTime - m_polishStartTime) >= 0.30f;
            bool batchSettled = (m_elapsedTime - m_streamEndTime) >= 0.075f;
            if (minDwellMet && batchSettled) {
                revealBufferedResponse();
            }
        }
    }

    // Direct sub-rect DXGI desktop capture with dirty-rect filtering + 60 Hz burst on motion behind glass:
    // - Static desktop or changes outside the pill: 0 copies, 0 blur, 0 draw, 0 Present.
    // - Motion behind the pill: copies ONLY the active pill sub-rect directly from DXGI (no full-monitor copy!)
    //   and bursts smoothly at 60 Hz, dropping back to 0 FPS rendering 350 ms after motion stops.
    auto rectContains = [](const RECT& outer, const RECT& inner) {
        return inner.left >= outer.left && inner.top >= outer.top &&
               inner.right <= outer.right && inner.bottom <= outer.bottom;
    };

    RECT activeCanvasRect = computeActiveBackdropCanvasRect();
    RECT canvasScreenRect = {
        m_canvasScreenLeft,
        m_canvasScreenTop,
        m_canvasScreenLeft + (int)m_canvasPhysW,
        m_canvasScreenTop + (int)m_canvasPhysH
    };
    RECT activeScreenRect = {
        m_canvasScreenLeft + activeCanvasRect.left,
        m_canvasScreenTop  + activeCanvasRect.top,
        m_canvasScreenLeft + activeCanvasRect.right,
        m_canvasScreenTop  + activeCanvasRect.bottom
    };

    bool activeOutsideValid = !rectContains(m_validCanvasRect, activeCanvasRect);
    bool needFullCanvas = m_positionDirty || !m_capture.hasValidFrame() ||
                          (m_outsideActiveStale && activeOutsideValid);
    if (!rectContains(m_blurredCanvasRect, activeCanvasRect)) {
        m_backdropDirty = true;
    }

    bool backdropBurstActive = (m_elapsedTime < m_backdropBurstUntil);
    float backdropInterval = (activeMotion || backdropBurstActive) ? 0.0155f : 0.030f;
    bool backdropDue = needFullCanvas ||
                       (m_lastBackdropCaptureTime < 0.0f) ||
                       ((m_elapsedTime - m_lastBackdropCaptureTime) >= backdropInterval);

    bool backdropUpdated = false;
    bool outsideDirty = false;
    bool backdropChangedThisTick = false;
    // In Screen-Capture / Recording Mode (WDA_NONE), freeze the clean pre-wake desktop backdrop
    // while the HUD window is visible so DXGI/GDI never re-captures the glass pill onto itself.
    bool skipLiveRecaptureForRecording = m_allowScreenCapture && m_windowShown && m_capture.hasValidFrame();
    if (skipLiveRecaptureForRecording) {
        m_positionDirty = false;
    } else if (backdropDue) {
        m_lastBackdropCaptureTime = m_elapsedTime;
        m_capture.captureRegion(
            m_d3dDevice.Get(),
            m_d3dContext.Get(),
            m_monitor,
            canvasScreenRect,
            activeScreenRect,
            m_backdropSharpTex.Get(),
            0,
            needFullCanvas,
            backdropUpdated,
            outsideDirty
        );
        m_positionDirty = false;
        if (needFullCanvas && backdropUpdated) {
            m_validCanvasRect = { 0, 0, (LONG)m_canvasPhysW, (LONG)m_canvasPhysH };
            m_outsideActiveStale = false;
        } else if (outsideDirty) {
            m_outsideActiveStale = true;
            m_validCanvasRect = activeCanvasRect;
        }
        if (backdropUpdated && !needFullCanvas) {
            // Pixels behind the pill actually moved -> burst smoothly at 60 Hz for 350 ms
            m_backdropBurstUntil = m_elapsedTime + 0.35f;
        }
    }

    if (backdropUpdated || m_backdropDirty) {
        if (m_capture.hasValidFrame()) {
            runDualKawaseBlur(activeCanvasRect);
        }
        m_backdropDirty = false;
        backdropChangedThisTick = true;
    }

    // Check periodic idle visual events (async images, 5 Hz animated cards, code "Copied" badge expiry, caret pulse)
    bool imageReady = (m_images.readyVersion() != m_lastImageReadyVer);
    if (imageReady) {
        m_responseLayerDirty = true;
    }

    bool copiedBadgeExpired = (m_codeCopiedUntilTime > 0.0f && m_elapsedTime >= m_codeCopiedUntilTime);
    if (copiedBadgeExpired) {
        m_codeCopiedUntilTime = -1.0f;
        m_responseLayerDirty = true;
    }

    bool animatedCardDue = (m_phase == PillPhase::Responding) &&
                           m_cards.hasAnimatedCard(m_elapsedTime) &&
                           ((m_lastAnimCardRedrawTime < 0.0f) || ((m_elapsedTime - m_lastAnimCardRedrawTime) >= 0.20f));

    bool caretPulseDue = isCaretAnimating() &&
                         ((m_lastCaretRenderTime < 0.0f) || ((m_elapsedTime - m_lastCaretRenderTime) >= 0.045f));

    // Zero-GPU idle fast-path: if nothing moved, changed, or ticked visually, skip all D3D11/D2D passes & Present!
    bool mustRender = m_frameDirty ||
                      activeMotion ||
                      backdropChangedThisTick ||
                      imageReady ||
                      copiedBadgeExpired ||
                      animatedCardDue ||
                      caretPulseDue;
    if (!mustRender) {
        return true;
    }

    // Volume-preserving liquid squash-and-stretch while the Input pill overshoots wide,
    // dynamic vertical growth for multiline Shift+Enter input, and narrower width in Live Listening mode
    if (m_phase == PillPhase::Input) {
        float targetW = m_liveMode ? kInputLivePillW : kInputPillW;
        m_pillW.target = targetW;
        float desiredH = targetInputPillH();
        float overW = std::max(0.0f, m_pillW.value - targetW);
        float stretchedH = std::clamp(desiredH - overW * 0.088f, 44.0f, kInputMaxPillH);
        m_pillH.target = stretchedH;
        m_cornerR.target = std::min(stretchedH * 0.5f, kInputCornerR);
    }

    // Steady response canvas sizing (inline follow-up bar sits at the bottom of the scroll flow — no hover expand!)
    m_followupDeploy.snap(0.0f);
    if (m_phase == PillPhase::Responding) {
        float viewportH = std::clamp(totalResponseDocH(), kResponseMinViewportH, kResponseMaxViewportH);
        m_pillW.target = kResponsePillW;
        m_pillH.target = kResponseTopPad + viewportH + kResponseBottomPad;
        m_cornerR.target = kResponseCornerR;
    }

    // Step spring animations (lively underdamped stretch for Input bloom & Liquid Squash expanded transitions)
    if (m_phase == PillPhase::Hidden && m_liquidSquashHide) {
        m_hideTransitionTime += simDt;
        if (m_hideTransitionTime >= 0.075f) {
            m_opacity.target = 0.0f;
        }
    }

    float wStiff = (m_phase == PillPhase::Input) ? 255.0f
                 : (m_phase == PillPhase::Hidden ? (m_liquidSquashHide ? 320.0f : 360.0f)
                 : (m_liquidSquashRestore ? 300.0f : 300.0f));
    float wDamp  = (m_phase == PillPhase::Input) ? 12.5f
                 : (m_phase == PillPhase::Hidden ? (m_liquidSquashHide ? 18.0f : 28.0f)
                 : (m_liquidSquashRestore ? 13.0f : 21.0f));
    float hStiff = (m_phase == PillPhase::Input) ? 270.0f
                 : (m_phase == PillPhase::Hidden ? (m_liquidSquashHide ? 260.0f : 360.0f)
                 : (m_liquidSquashRestore ? 235.0f : (m_liveMode ? 255.0f : 290.0f)));
    float hDamp  = (m_phase == PillPhase::Input) ? 14.0f
                 : (m_phase == PillPhase::Hidden ? (m_liquidSquashHide ? 17.5f : 28.0f)
                 : (m_liquidSquashRestore ? 14.8f : (m_liveMode ? 17.5f : 17.0f)));
    float rDamp  = (m_liquidSquashHide || m_liquidSquashRestore) ? (hDamp + 2.0f) : hDamp;
    float opStiff = (m_phase == PillPhase::Hidden) ? 340.0f : (m_liquidSquashRestore ? 420.0f : 380.0f);
    float opDamp  = (m_phase == PillPhase::Hidden) ? (m_liquidSquashHide ? 25.0f : 28.0f) : (m_liquidSquashRestore ? 26.0f : 30.0f);

    m_pillW.step(simDt, wStiff, wDamp);
    m_pillH.step(simDt, hStiff, hDamp);
    m_cornerR.step(simDt, hStiff, rDamp);
    m_opacity.step(simDt, opStiff, opDamp);
    if (m_liquidSquashRestore) {
        m_pillH.value = std::min(m_pillH.value, kCanvasLogicalH - kShadowPadLogical * 2.0f);
        m_cornerR.value = std::min(m_cornerR.value, std::min(m_pillW.value, m_pillH.value) * 0.5f);
        if (m_pillW.isSettled() && m_pillH.isSettled() && m_cornerR.isSettled() && m_opacity.isSettled()) {
            m_liquidSquashRestore = false;
        }
    }
    m_thinkingBlend.step(simDt, 240.0f, 22.0f);
    m_responseFade.step(simDt, 260.0f, 24.0f);
    m_liveBlend.step(simDt, 310.0f, 26.0f);
    if (m_phase == PillPhase::Responding && m_responseReveal < 1.0f) {
        m_responseReveal = std::min(1.0f, m_responseReveal + simDt / kResponseRevealDurationSec);
    }

    // Step Apple Liquid Glass Responding Live <-> Command Bar coupled springs
    if (m_phase == PillPhase::Responding) {
        m_respTransitionTime += simDt;
        if (!m_liveMode) {
            if (m_respTransitionTime >= 0.055f && m_respBarInner.target < 1.0f) {
                m_respBarInner.target = 1.0f;
            }
            if (m_respTransitionTime >= 0.095f && m_respOrbPop.target < 1.0f) {
                m_respOrbPop.velocity = 4.4f;
                m_respOrbPop.target = 1.0f;
            }
        }
        m_respBarShell.step(simDt, m_liveMode ? 310.0f : 270.0f, m_liveMode ? 24.0f : 18.0f);
        m_respBarScaleX.step(simDt, m_liveMode ? 240.0f : 290.0f, m_liveMode ? 21.0f : 15.5f);
        m_respBarScaleY.step(simDt, m_liveMode ? 250.0f : 300.0f, m_liveMode ? 21.0f : 15.0f);
        m_respBarOffsetY.step(simDt, m_liveMode ? 260.0f : 285.0f, m_liveMode ? 20.0f : 15.5f);
        m_respBarInner.step(simDt, m_liveMode ? 380.0f : 240.0f, m_liveMode ? 28.0f : 20.0f);
        m_respOrbPop.step(simDt, m_liveMode ? 360.0f : 340.0f, m_liveMode ? 24.0f : 14.5f);
        m_respGlowSpread.step(simDt, m_liveMode ? 195.0f : 290.0f, m_liveMode ? 16.5f : 22.0f);
        m_respGlowHeight.step(simDt, m_liveMode ? 210.0f : 280.0f, m_liveMode ? 13.5f : 22.0f);
        m_respHoverGlow.step(simDt, 240.0f, 20.0f);
        m_respHoverX.step(simDt, 190.0f, 18.0f);
        m_respHintSpring.step(simDt, 280.0f, 18.0f);
        m_respRippleAmt = std::max(0.0f, m_respRippleAmt - simDt * 2.5f);
    }

    // Smooth dual user/AI voice levels at 60/120Hz (fast attack, silky release)
    float uTarget = m_liveMode ? m_liveUserTarget : 0.0f;
    float aTarget = m_liveMode ? m_liveAiTarget : 0.0f;
    float uRate = (uTarget > m_liveUserLevel) ? 20.0f : 6.5f;
    float aRate = (aTarget > m_liveAiLevel) ? 20.0f : 6.5f;
    m_liveUserLevel += (uTarget - m_liveUserLevel) * std::min(1.0f, simDt * uRate);
    m_liveAiLevel += (aTarget - m_liveAiLevel) * std::min(1.0f, simDt * aRate);
    if (m_liveUserLevel < 0.002f) m_liveUserLevel = 0.0f;
    if (m_liveAiLevel < 0.002f) m_liveAiLevel = 0.0f;

    // Ensure capsule/sphere corner radius never lags behind shrinking width/height on hide
    if (m_phase == PillPhase::Hidden) {
        if (m_liquidSquashHide) {
            // Clamp downward ONLY so expanded card squashes cleanly as a supple capsule (never pops into a beach ball)
            m_cornerR.value = std::min(m_cornerR.value, std::min(m_pillW.value, m_pillH.value) * 0.5f);
        } else {
            m_cornerR.value = std::min(m_pillW.value, m_pillH.value) * 0.5f;
        }
    }

    // Smooth status label fade & connector icon morph
    if (m_statusFade < 1.0f) {
        m_statusFade = std::min(1.0f, m_statusFade + simDt * 6.5f);
        if (m_statusFade >= 1.0f) m_prevThinkingLayout.Reset();
    }
    bool hasConnIcon = (m_phase == PillPhase::Thinking) &&
                       (m_icons.resolveConnectorIcon(m_statusTagUtf8, m_activeConnector) != nullptr);
    float iconTarget = hasConnIcon ? 1.0f : 0.0f;
    m_iconMorph += (iconTarget - m_iconMorph) * std::min(1.0f, simDt * 11.0f);
    if (std::fabs(iconTarget - m_iconMorph) < 0.005f) {
        m_iconMorph = iconTarget;
    }

    // Smooth response scrolling + rubber-band spring bounce at top/bottom ends
    m_responseBaseScrollY += (m_responseTargetScrollY - m_responseBaseScrollY) * std::min(1.0f, simDt * 16.0f);
    if (std::fabs(m_responseTargetScrollY - m_responseBaseScrollY) < 0.2f) {
        m_responseBaseScrollY = m_responseTargetScrollY;
    }
    m_scrollOverscroll.target = 0.0f;
    m_scrollOverscroll.step(simDt, 240.0f, 16.5f);
    if (std::abs(m_scrollOverscroll.value) < 0.04f && std::abs(m_scrollOverscroll.velocity) < 0.4f) {
        m_scrollOverscroll.snap(0.0f);
    }
    m_responseScrollY = m_responseBaseScrollY + m_scrollOverscroll.value;

    // Once the pill shrinks & fades away, hide the HUD window immediately and release desktop capture.
    if (m_phase == PillPhase::Hidden && m_opacity.value <= 0.01f) {
        hidePillWindow();
        m_capture.release();
        return false;
    }

    FollowupGeom followup = computeFollowupGeom(m_pillW.value, m_pillH.value);
    float spanW = m_pillW.value;
    float spanH = m_pillH.value;

    // Update tight-fit HWND placement + DirectComposition offset (zero swapchain resize!)
    updateWindowPlacement(spanW, spanH);

    // 1. D3D11 Refractive Liquid Glass pass (outer bubble)
    float clampedOpacity = std::clamp(m_opacity.value, 0.0f, 1.0f);
    renderGlassPass(
        m_pillW.value,
        m_pillH.value,
        m_cornerR.value,
        clampedOpacity,
        std::clamp(m_thinkingBlend.value, 0.0f, 1.0f),
        followup
    );

    // 1b. Volumetric blurry audio-reactive Gemini Live glow (for minimized Input & Thinking pills)
    if (m_phase == PillPhase::Input || m_phase == PillPhase::Thinking) {
        float liveAmt = std::clamp(m_liveBlend.value, 0.0f, 1.0f);
        if (liveAmt > 0.02f) {
            float pillLeft = (kCanvasLogicalW - m_pillW.value) * 0.5f;
            float pillTop = kShadowPadLogical + std::max(0.0f, (kInputPillH - m_pillH.value) * 0.5f);
            float glowAlpha = clampedOpacity * liveAmt;
            if (m_phase == PillPhase::Input) {
                float inputReveal = std::clamp((m_pillW.value - 140.0f) / 140.0f, 0.0f, 1.0f);
                glowAlpha *= inputReveal * std::clamp((liveAmt - 0.10f) / 0.90f, 0.0f, 1.0f);
            } else {
                glowAlpha *= 0.72f;
            }
            if (glowAlpha > 0.01f) {
                renderLiveGlowPass(
                    m_backbufferRTV.Get(),
                    pillLeft,
                    pillTop,
                    m_pillW.value,
                    m_pillH.value,
                    m_cornerR.value,
                    glowAlpha,
                    0.0f,
                    kCanvasLogicalH
                );
            }
        }
    }

    // 1c. Volumetric blurry audio-reactive Gemini Live glow across the ENTIRE bottom of the expanded Responding pill
    //     (drawn over smoked glass & behind response text/cards so text stays razor-crisp and zero card redraws occur)
    if (m_phase == PillPhase::Responding && clampedOpacity > 0.02f) {
        float respAlpha = clampedOpacity * std::clamp(m_responseFade.value, 0.0f, 1.0f);
        float spread = std::clamp(m_respGlowSpread.value, 0.0f, 1.15f);
        float glowA = respAlpha * std::clamp(spread * 1.15f, 0.0f, 1.0f);
        if (glowA > 0.005f || m_respRippleAmt > 0.005f) {
            float pillLeft = (kCanvasLogicalW - m_pillW.value) * 0.5f;
            float pillTop = kShadowPadLogical + std::max(0.0f, (kInputPillH - m_pillH.value) * 0.5f);
            float bandH = std::min(m_pillH.value, 138.0f);
            renderLiveGlowPass(
                m_backbufferRTV.Get(),
                pillLeft,
                pillTop,
                m_pillW.value,
                m_pillH.value,
                m_cornerR.value,
                glowA,
                0.0f,
                kCanvasLogicalH,
                bandH,
                spread,
                std::clamp(m_respGlowHeight.value, 0.0f, 1.55f),
                std::clamp(m_respHoverGlow.value, 0.0f, 1.0f),
                m_respHoverX.value,
                m_respRippleAmt,
                m_respRippleX
            );
        }
    }

    // 2. Response text top/bottom edge blur + floating frosted internal command pill pass
    renderResponseAndFloatingGlass(
        m_pillW.value,
        m_pillH.value,
        m_cornerR.value,
        clampedOpacity,
        followup
    );

    // 3. Direct2D / DirectWrite crisp foreground UI pass
    renderUiOverlay(
        m_pillW.value,
        m_pillH.value,
        m_cornerR.value,
        clampedOpacity,
        followup
    );

    // Present synced to VSync (smooth 60/120Hz with zero tearing)
    m_swapChain->Present(1, 0);
    m_prevRenderedPillW = spanW;
    m_prevRenderedPillH = spanH;
    m_frameDirty = false;
    if (isCaretAnimating()) {
        m_lastCaretRenderTime = m_elapsedTime;
    }
    if (outPresented) *outPresented = true;
    return true;
}
