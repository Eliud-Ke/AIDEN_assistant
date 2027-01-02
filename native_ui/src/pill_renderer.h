#pragma once

#include "a2ui_renderer.h"
#include "app_state.h"
#include "cards_renderer.h"
#include "desktop_capture.h"
#include "icon_cache.h"
#include "image_loader.h"
#include "markdown_renderer.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <d2d1_1.h>
#include <dwrite_1.h>
#include <wrl/client.h>

#include <string>
#include <vector>

class PillRenderer {
public:
    static constexpr float kCanvasLogicalW = 660.0f;
    static constexpr float kCanvasLogicalH = 560.0f;
    static constexpr float kShadowPadLogical = 4.0f;

    PillRenderer() = default;
    ~PillRenderer() { shutdown(); }

    bool init(HWND hwnd);
    void shutdown();
    void setAllowScreenCapture(bool allow);
    bool isScreenCaptureAllowed() const { return m_allowScreenCapture; }

    // State transitions
    void wakeToInput(HMONITOR targetMonitor, bool connectedToBackend);
    void softHideAnimated();
    void restoreFromSoftHide(HMONITOR targetMonitor, bool connectedToBackend);
    void hideAnimated();
    void hideImmediate();
    void enterThinking(const std::string& tag, const std::string& connector = "");
    void updateStatusTag(const std::string& tag, const std::string& connector = "");
    void beginResponseStream();
    void updateResponseText(const std::string& utf8Markdown, bool isFinal);
    void addA2uiSurface(const std::string& utf8SurfaceJson);
    void addUiCard(const std::string& cardType, const std::string& utf8CardJson);
    void onAgyPlanEvent(const std::string& type, const std::string& rawJson);
    void onAgyWorkEvent(const std::string& type, const std::string& rawJson);
    void onAgySessionWarm(const std::string& rawJson);
    void showErrorText(const std::string& utf8Error);
    void setBackendConnected(bool connected);
    void onLiveStatus(const std::string& status);
    void setLiveAudioLevels(float userLevel, float aiLevel);
    void returnToListeningPill();
    bool consumeLiveToggle(bool& outWantLive);
    bool isLiveMode() const { return m_liveMode; }
    bool wantsHandCursor() const {
        return m_hoverLiveBtn || m_hoverBottomGlow ||
               m_cards.isHoveringInteractive() || m_a2ui.isHoveringInteractive() ||
               m_agyWork.hoverStopBtn || m_agyWork.hoverShowAllBtn ||
               m_agyWork.hoverSummaryBtn || m_agyWarm.hoverCloseBtn;
    }

    // Input handling (returns true if command/action should be dispatched via WS)
    bool onChar(wchar_t ch);
    bool onKeyDown(WPARAM vk, std::string& outSubmittedCommand);
    bool onMouseMove(int clientX, int clientY, CardAction& outCardAction);
    bool onMouseDown(int clientX, int clientY, std::string& outSubmittedCommand, A2UIAction& outA2uiAction, CardAction& outCardAction);
    bool onMouseUp(int clientX, int clientY, CardAction& outCardAction);
    void onCaptureChanged();
    void onMouseWheel(int delta);
    void onMouseLeave();

    // Frame tick: advances springs, captures desktop backdrop, renders D3D11 glass + D2D UI
    // Returns true if the HUD is still visible / animating, false when completely parked hidden.
    // Sets *outPresented (if non-null) to true when a frame was rendered & presented, false on zero-GPU idle skip.
    bool tickAndRender(bool* outPresented = nullptr);

    // Adaptive frame-pacing queries for main message loop:
    // - isAnimating(): true while HUD is visible or fading out (false => block in GetMessageW).
    // - needsContinuousRender(): true during active motion, Thinking, Live, Streaming, or dirty frame (60/120 Hz VSync).
    // - idleWaitTimeoutMs(): sleep interval in MsgWaitForMultipleObjects when visible & visually idle.
    bool needsContinuousRender() const;
    DWORD idleWaitTimeoutMs() const;
    void onAsyncImageReady();

    PillPhase phase() const { return m_phase; }
    bool isSoftHidden() const { return m_softHidden; }
    PillPhase standbyPhase() const { return m_standbyPhase; }
    bool isVisibleOnScreen() const { return m_windowShown; }
    bool isAnimating() const { return m_windowShown || m_phase != PillPhase::Hidden; }

private:
    void hidePillWindow();
    bool createDeviceAndShaders();
    bool createSwapChainAndTargets(UINT physW, UINT physH);
    bool createTextFormats();
    void updateMonitorGeometry(HMONITOR monitor);
    void updateWindowPlacement(float pillW, float pillH);

    void rebuildResponseLayout();
    void updateResponseMetrics();
    void rebuildInputLayout();
    void rebuildThinkingLayout();
    MarkdownResources makeMarkdownResources() const;
    A2UIResources makeA2uiResources() const;
    CardRenderResources makeCardResources();
    float cardsSectionOffsetY() const;
    float a2uiSectionOffsetY() const;
    float agyWorkSectionOffsetY() const;
    bool shouldShowAgyWarmChip() const;
    float agyWarmChipOffsetY() const;
    float followupSectionOffsetY() const;
    float totalResponseDocH() const;
    void relayoutAgyWorkCard(float contentWidth);
    void drawAgyWorkCard(float originX, float originY, float width, float clipTop, float clipBot);
    void drawAgyWarmChip(float originX, float originY, float width, float clipTop, float clipBot);
    void scrollToFollowupBar();
    void applyResponseScrollDelta(float step);
    void resetResponseScroll();
    void drawGlowingCaret(float cxPos, float centerY, float caretAlpha);
    void drawInputBar(float barLeft, float barTop, float barW, float barH, const wchar_t* placeholder, float alphaScale, bool animateCaret);
    void toggleLiveMode(float clickNormX = 0.76f);
    void triggerRespondingLiveAnim(bool enteringLive, float clickNormX);
    void resetRespondingLiveSprings(bool liveActive);
    bool hasActiveMotionOrPhase() const;
    bool isCaretAnimating() const;
    void markFrameDirty() { m_frameDirty = true; }
    bool hitTestCmdActionBtn(float cx, float cy, float barLeft, float barTop, float barW, float barH) const;
    bool hitTestBottomGlowZone(float cx, float cy, float pillLeft, float pillTop, float pillW, float pillH) const;
    void drawLiveWaveformIcon(float cx, float cy, float scale, float alpha);
    void drawKeyboardIcon(float cx, float cy, float scale, float alpha);
    void drawCmdActionButton(float barLeft, float barTop, float barW, float barH, float alpha, bool hover);
    void drawRespondingLiveOrbButton(float barLeft, float barTop, float barW, float barH, float alpha, bool hover, float orbScale);
    void drawBottomGlowHoverHint(float pillLeft, float pillTop, float pillW, float pillH, float respAlpha);
    void drawListeningLabel(float leftX, float centerY, float alpha);
    void renderLiveGlowPass(
        ID3D11RenderTargetView* targetRTV,
        float left,
        float top,
        float w,
        float h,
        float cornerR,
        float alpha,
        float clipTop,
        float clipBot,
        float glowBandH = -1.0f,
        float spread = 1.0f,
        float heightBoost = 1.0f,
        float hoverAmt = 0.0f,
        float hoverXNorm = 0.0f,
        float rippleAmt = 0.0f,
        float rippleXNorm = 0.0f
    );
    std::string pickNextPolishTag();
    void revealBufferedResponse();

    struct FollowupGeom {
        bool active = false;
        float centerX = 0.0f;
        float centerY = 0.0f;
        float width = 0.0f;
        float height = 0.0f;
        float cornerR = 0.0f;
        float opacity = 0.0f;
        float uiAlpha = 0.0f;
        float bottomWarp = 0.0f;
    };

    void runDualKawaseBlur(const RECT& activeCanvasRect);
    RECT computeActiveBackdropCanvasRect() const;
    float computeInputBoxWidth() const;
    float targetInputPillH() const;
    float targetFollowupPillH() const;
    FollowupGeom computeFollowupGeom(float pillW, float pillH) const;
    void renderGlassPass(float pillW, float pillH, float cornerR, float opacity, float thinkingAmt, const FollowupGeom& followup);
    void renderResponseAndFloatingGlass(float pillW, float pillH, float cornerR, float opacity, const FollowupGeom& followup);
    void renderUiOverlay(float pillW, float pillH, float cornerR, float opacity, const FollowupGeom& followup);

    void pasteFromClipboard();
    void copyToClipboard();
    void copyTextToClipboard(const std::wstring& text);

    HWND m_hwnd = nullptr;
    HMONITOR m_monitor = nullptr;
    RECT m_monitorFullRect{};
    RECT m_monitorWorkArea{};
    float m_dpiScale = 1.0f;
    UINT m_monitorRefreshHz = 60;

    UINT m_canvasPhysW = 0;
    UINT m_canvasPhysH = 0;
    int m_canvasScreenLeft = 0;
    int m_canvasScreenTop = 0;
    int m_lastWinX = 0;
    int m_lastWinY = 0;
    int m_lastWinW = 0;
    int m_lastWinH = 0;

    // D3D11 core
    Microsoft::WRL::ComPtr<ID3D11Device> m_d3dDevice;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_d3dContext;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> m_swapChain;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_backbufferTex;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_backbufferRTV;

    // Shaders & pipeline state
    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vsFullscreen;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_psKawaseDown;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_psKawaseUp;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_psBackdropKawaseDown;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_psBackdropKawaseUp;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_psLiquidGlass;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_psResponseComp;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_psLiveGlow;
    Microsoft::WRL::ComPtr<ID3D11BlendState> m_premulBlendState;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> m_scissorRS;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_linearClampSampler;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_cbBlur;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_cbGlass;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_cbResponseComp;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_cbLiveGlow;

    // Backdrop & Dual-Kawase blur chain textures
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_backdropSharpTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_backdropSharpSRV;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_responseLayerTex;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_responseLayerRTV;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_responseLayerSRV;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> m_responseLayerBitmap;

    struct BlurTarget {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        UINT width = 0;
        UINT height = 0;
    };
    BlurTarget m_blurHalf;
    BlurTarget m_blurQuarter;
    BlurTarget m_blurEighth;
    BlurTarget m_blurOut;
    BlurTarget m_responseBlurOut;

    // DirectComposition
    Microsoft::WRL::ComPtr<IDCompositionDevice> m_dcompDevice;
    Microsoft::WRL::ComPtr<IDCompositionTarget> m_dcompTarget;
    Microsoft::WRL::ComPtr<IDCompositionVisual> m_dcompVisual;

    // Direct2D & DirectWrite
    Microsoft::WRL::ComPtr<ID2D1Factory1> m_d2dFactory;
    Microsoft::WRL::ComPtr<ID2D1Device> m_d2dDevice;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> m_d2dContext;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> m_d2dTargetBitmap;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> m_brush;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> m_boldBrush;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> m_codeBrush;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> m_linkBrush;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> m_kwBrush;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> m_strBrush;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> m_numBrush;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> m_commentBrush;
    Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> m_caretCoolGlowBrush;
    Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> m_caretWarmGlowBrush;
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> m_unitStarGeom;
    Microsoft::WRL::ComPtr<ID2D1RoundedRectangleGeometry> m_pillClipGeom;
    float m_cachedClipLeft = -1.0f;
    float m_cachedClipTop = -1.0f;
    float m_cachedClipW = -1.0f;
    float m_cachedClipH = -1.0f;
    float m_cachedClipR = -1.0f;
    std::wstring m_uiFontFamily = L"Segoe UI";
    std::wstring m_monoFontFamily = L"Cascadia Code";

    Microsoft::WRL::ComPtr<IDWriteFactory> m_dwriteFactory;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_inputFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_thinkingFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_responseFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_codeFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_codeHeaderFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_tableCellFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_a2uiTitleFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_a2uiBodyFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_a2uiCaptionFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_a2uiMetricFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_heroTempFormat;

    Microsoft::WRL::ComPtr<IDWriteTextLayout> m_inputLayout;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> m_thinkingLayout;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> m_prevThinkingLayout;
    MarkdownDocument m_responseDoc;
    NativeCardHost m_cards;
    A2UISurfaceHost m_a2ui;
    AsyncImageCache m_images;

    struct AgyStepItem {
        std::wstring text;
        bool isActive = false;
        float measuredH = 18.0f;
    };

    struct AgyWorkState {
        bool active = false;
        std::string jobId;
        std::string task;
        std::string status = "running"; // "running" | "completed" | "failed"
        std::wstring summaryW;
        int elapsedSec = 0;
        std::vector<AgyStepItem> steps;
        bool stopping = false;
        bool showAllSteps = false;
        bool showSummary = false;
        float totalH = 0.0f;
        float summaryBoxH = 0.0f;
        // Interactive hit rects in card-local coordinates (0..width, 0..totalH)
        D2D1_RECT_F stopBtnRect{};
        D2D1_RECT_F showAllBtnRect{};
        D2D1_RECT_F summaryBtnRect{};
        bool hasStopBtn = false;
        bool hasShowAllBtn = false;
        bool hasSummaryBtn = false;
        bool hoverStopBtn = false;
        bool hoverShowAllBtn = false;
        bool hoverSummaryBtn = false;
    };

    struct AgyWarmState {
        bool warm = false;
        std::string cwd;
        std::wstring labelW;
        D2D1_RECT_F closeBtnRect{}; // in chip-local coordinates (0..width, 0..28)
        bool hasCloseBtn = false;
        bool hoverCloseBtn = false;
    };

    AgyWorkState m_agyWork;
    AgyWarmState m_agyWarm;

    DesktopCapture m_capture;
    IconCache m_icons;

    // UI State
    PillPhase m_phase = PillPhase::Hidden;
    bool m_softHidden = false;
    PillPhase m_standbyPhase = PillPhase::Input;
    bool m_windowShown = false;
    bool m_allowScreenCapture = false;
    bool m_backendConnected = false;
    bool m_backdropDirty = true;
    float m_lastBackdropCaptureTime = -1.0f;
    float m_backdropBurstUntil = -1.0f;
    RECT m_validCanvasRect{};
    RECT m_blurredCanvasRect{};
    bool m_outsideActiveStale = false;
    bool m_responseLayerDirty = true;
    bool m_frameDirty = true;
    float m_cachedRespPillW = 0.0f;
    float m_cachedRespPillH = 0.0f;
    float m_cachedRespScrollY = -99999.0f;
    float m_lastAnimCardRedrawTime = -1.0f;
    float m_lastCaretRenderTime = -1.0f;
    float m_codeCopiedUntilTime = -1.0f;
    uint64_t m_lastImageReadyVer = 0;

    // Text input state
    std::wstring m_inputText;
    size_t m_caretPos = 0;
    bool m_selectAll = false;
    float m_caretBlinkTime = 0.0f;
    float m_inputScrollY = 0.0f;
    float m_inputContentH = 24.0f;

    // Thinking state
    std::string m_statusTagUtf8 = "Thinking";
    std::string m_activeConnector;
    std::wstring m_statusTextW = L"Thinking";
    float m_statusFade = 1.0f;
    float m_iconMorph = 0.0f; // 0 = constellation spinner, 1 = connector icon
    float m_thinkingMeasuredW = 90.0f;

    // Response state
    std::wstring m_responseRawW;
    float m_responseContentH = 44.0f;
    float m_responseBaseScrollY = 0.0f;
    float m_responseScrollY = 0.0f;
    float m_responseTargetScrollY = 0.0f;
    SpringFloat m_scrollOverscroll;
    bool m_isStreaming = false;
    bool m_polishingResponse = false;
    bool m_responseReadyToReveal = false;
    bool m_responseDocDirty = false;
    float m_polishStartTime = 0.0f;
    float m_polishRotateTimer = 0.0f;
    float m_streamEndTime = 0.0f;
    int m_lastPolishIdx = -1;

    // Hover state
    bool m_hoverFollowupZone = false;
    bool m_hoverLiveBtn = false;
    bool m_hoverBottomGlow = false;
    bool m_liveMode = false;
    bool m_liveTogglePending = false;
    bool m_liveToggleTarget = false;
    std::wstring m_liveStatusLabel = L"Connecting...";
    float m_liveUserTarget = 0.0f;
    float m_liveAiTarget = 0.0f;
    float m_liveUserLevel = 0.0f;
    float m_liveAiLevel = 0.0f;
    bool m_followupTypingOpen = false;
    bool m_positionDirty = false;

    // Spring animations
    SpringFloat m_pillW;
    SpringFloat m_pillH;
    SpringFloat m_cornerR;
    SpringFloat m_opacity;
    SpringFloat m_thinkingBlend;
    SpringFloat m_responseFade;
    SpringFloat m_followupDeploy;
    SpringFloat m_liveBlend;
    float m_responseReveal = 1.0f;
    bool m_responseRevealBlurActive = false;
    bool m_liquidSquashHide = false;
    bool m_liquidSquashRestore = false;
    float m_hideTransitionTime = 0.0f;

    // Apple Liquid Glass Responding Live <-> Command Bar coupled springs
    SpringFloat m_respBarShell;
    SpringFloat m_respBarScaleX;
    SpringFloat m_respBarScaleY;
    SpringFloat m_respBarOffsetY;
    SpringFloat m_respBarInner;
    SpringFloat m_respOrbPop;
    SpringFloat m_respGlowSpread;
    SpringFloat m_respGlowHeight;
    SpringFloat m_respHoverGlow;
    SpringFloat m_respHoverX;
    SpringFloat m_respHintSpring;
    float m_respTransitionTime = 10.0f;
    float m_respRippleAmt = 0.0f;
    float m_respRippleX = 0.0f;

    float m_prevRenderedPillW = 0.0f;
    float m_prevRenderedPillH = 0.0f;

    LARGE_INTEGER m_qpcFreq{};
    LARGE_INTEGER m_lastFrameQpc{};
    float m_elapsedTime = 0.0f;
};
