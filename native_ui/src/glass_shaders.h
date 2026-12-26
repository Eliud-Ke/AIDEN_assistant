#pragma once

// Embedded HLSL Shaders for Apple-Inspired Obsidian Smoked Refracting Glass & Dual-Kawase Blur
// Compiled via D3DCompile (SM 5.0) at startup.

static const char* kGlassShadersHLSL = R"HLSL(
struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOut VS_Fullscreen(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.uv = uv;
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

SamplerState gSampler : register(s0);

// -----------------------------------------------------------------------------
// Smooth Separable Gaussian Blur (Acrylic / Mica Frost, zero bloom artifacts)
// -----------------------------------------------------------------------------
Texture2D gBlurInput : register(t0);

cbuffer BlurParams : register(b0) {
    float2 gTexelSize;
    float  gBlurOffset;
    float  gBlurPad;
};

float4 PS_GaussianH(VSOut input) : SV_Target {
    float2 uv = input.uv;
    float  sigma = 3.2;
    float  inv2s2 = 0.5 / (sigma * sigma);
    float4 sum = 0.0;
    float  wSum = 0.0;
    [unroll]
    for (int k = -6; k <= 6; ++k) {
        float fk = (float)k;
        float w = exp(-(fk * fk) * inv2s2);
        sum += gBlurInput.Sample(gSampler, saturate(uv + float2(fk * gTexelSize.x * gBlurOffset, 0.0))) * w;
        wSum += w;
    }
    return sum / wSum;
}

float4 PS_GaussianV(VSOut input) : SV_Target {
    float2 uv = input.uv;
    float  sigma = 3.2;
    float  inv2s2 = 0.5 / (sigma * sigma);
    float4 sum = 0.0;
    float  wSum = 0.0;
    [unroll]
    for (int k = -6; k <= 6; ++k) {
        float fk = (float)k;
        float w = exp(-(fk * fk) * inv2s2);
        sum += gBlurInput.Sample(gSampler, saturate(uv + float2(0.0, fk * gTexelSize.y * gBlurOffset))) * w;
        wSum += w;
    }
    return sum / wSum;
}

// -----------------------------------------------------------------------------
// True Dual-Kawase Pyramid Blur (1/2 -> 1/4 -> 1/8 -> 1/4 -> 1/2)
// Creamy, artifact-free frosted glass smudge with zero text halo or striping.
// gTexelSize = 1 / sourceTextureSize.
// -----------------------------------------------------------------------------
float4 PS_KawaseDown(VSOut input) : SV_Target {
    float2 uv = input.uv;
    float2 hp = gTexelSize * (0.5 * gBlurOffset);
    float4 sum = gBlurInput.Sample(gSampler, uv) * 4.0;
    sum += gBlurInput.Sample(gSampler, saturate(uv - hp));
    sum += gBlurInput.Sample(gSampler, saturate(uv + hp));
    sum += gBlurInput.Sample(gSampler, saturate(uv + float2( hp.x, -hp.y)));
    sum += gBlurInput.Sample(gSampler, saturate(uv + float2(-hp.x,  hp.y)));
    return sum * 0.125;
}

float4 PS_KawaseUp(VSOut input) : SV_Target {
    float2 uv = input.uv;
    float2 hp = gTexelSize * (0.5 * gBlurOffset);
    float4 sum = 0.0;
    sum += gBlurInput.Sample(gSampler, saturate(uv + float2(-hp.x * 2.0, 0.0)));
    sum += gBlurInput.Sample(gSampler, saturate(uv + float2( hp.x * 2.0, 0.0)));
    sum += gBlurInput.Sample(gSampler, saturate(uv + float2(0.0, -hp.y * 2.0)));
    sum += gBlurInput.Sample(gSampler, saturate(uv + float2(0.0,  hp.y * 2.0)));
    sum += gBlurInput.Sample(gSampler, saturate(uv + float2(-hp.x, -hp.y))) * 2.0;
    sum += gBlurInput.Sample(gSampler, saturate(uv + float2( hp.x, -hp.y))) * 2.0;
    sum += gBlurInput.Sample(gSampler, saturate(uv + float2(-hp.x,  hp.y))) * 2.0;
    sum += gBlurInput.Sample(gSampler, saturate(uv + float2( hp.x,  hp.y))) * 2.0;
    return sum / 12.0;
}

// -----------------------------------------------------------------------------
// Apple Obsidian Smoked Refracting Glass Shader
// Deep smoked velvet-black top -> softly translucent refracting lower glass,
// crisp curved optical edge refraction, delicate lower hairline rim, zero shadow.
// -----------------------------------------------------------------------------
Texture2D gBackdropSharp : register(t0);
Texture2D gBackdropBlur  : register(t1);

cbuffer GlassParams : register(b0) {
    float2 gCanvasSize;     // Physical pixel size of swapchain
    float2 gPillCenter;     // Physical pixel center of primary glass pill
    float2 gPillHalfSize;   // Physical pixel half-width, half-height
    float  gCornerRadius;   // Physical pixel corner radius
    float  gOpacity;        // Master bloom opacity [0..1]
    float  gTime;           // Reserved
    float  gThinking;       // Reserved
    float  gHasBackdrop;    // 1.0 if real desktop capture texture is valid, else 0.0
    float  gDpiScale;       // Display DPI scale factor
    float2 gPill2Center;    // Physical pixel center of internal hover pill
    float2 gPill2HalfSize;  // Physical pixel half-width, half-height
    float  gPill2CornerR;   // Physical pixel corner radius of internal pill
    float  gPill2Opacity;   // Opacity of internal pill [0..1]
    float  gBottomWarp;     // Dynamic physical-pixel bottom bow while opening
    float  gPad2;
};

float sdRoundedBox(float2 p, float2 b, float r) {
    float2 q = abs(p) - b + float2(r, r);
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;
}

float calcOuterGlassSDF(float2 px, out float outYFrac, out float2 outNormCenter) {
    float2 p1 = px - gPillCenter;
    if (abs(gBottomWarp) > 0.01) {
        float xNorm = p1.x / max(gPillHalfSize.x, 1.0);
        float bow = saturate(1.0 - xNorm * xNorm);
        float bottomZone = smoothstep(-0.15, 0.95, p1.y / max(gPillHalfSize.y, 1.0));
        p1.y -= gBottomWarp * (bow * bow) * bottomZone;
    }
    float  r1 = min(gCornerRadius, min(gPillHalfSize.x, gPillHalfSize.y));
    outYFrac = saturate((p1.y + gPillHalfSize.y) / max(gPillHalfSize.y * 2.0, 1.0));
    outNormCenter = p1 / max(gPillHalfSize, float2(1.0, 1.0));
    return sdRoundedBox(p1, gPillHalfSize, r1);
}

float2 calcGlassNormal(float2 px) {
    float eps = max(1.0, 1.25 * gDpiScale);
    float dmy1;
    float2 dmy2;
    float dx = calcOuterGlassSDF(px + float2(eps, 0.0), dmy1, dmy2) - calcOuterGlassSDF(px - float2(eps, 0.0), dmy1, dmy2);
    float dy = calcOuterGlassSDF(px + float2(0.0, eps), dmy1, dmy2) - calcOuterGlassSDF(px - float2(0.0, eps), dmy1, dmy2);
    float2 g = float2(dx, dy);
    float len = length(g);
    return (len > 1e-5) ? (g / len) : float2(0.0, -1.0);
}

float hash12(float2 p) {
    float3 p3 = frac(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

float3 sampleRefractedBackdrop(float2 uv, float2 refractOffset, float chromaticStrength, float frostBlend) {
    if (gHasBackdrop < 0.5) {
        return float3(0.06, 0.07, 0.10);
    }

    float2 uvR = saturate(uv - refractOffset * (1.0 + chromaticStrength));
    float2 uvG = saturate(uv - refractOffset);
    float2 uvB = saturate(uv - refractOffset * (1.0 - chromaticStrength));

    float3 sharpCol = float3(
        gBackdropSharp.Sample(gSampler, uvR).r,
        gBackdropSharp.Sample(gSampler, uvG).g,
        gBackdropSharp.Sample(gSampler, uvB).b
    );

    float3 blurCol = float3(
        gBackdropBlur.Sample(gSampler, uvR).r,
        gBackdropBlur.Sample(gSampler, uvG).g,
        gBackdropBlur.Sample(gSampler, uvB).b
    );

    return lerp(sharpCol, blurCol, frostBlend);
}

float4 PS_LiquidGlass(VSOut input) : SV_Target {
    float2 px = input.uv * gCanvasSize;
    float  yFrac = 0.0;
    float2 normCenter = 0.0;
    float  d = calcOuterGlassSDF(px, yFrac, normCenter);

    // Anti-aliased pill silhouette (zero drop shadow)
    float aa = max(1.0, 1.15 * gDpiScale);
    float pillMask = 1.0 - smoothstep(-aa * 0.65, aa * 0.65, d);

    if (pillMask <= 0.001 || gOpacity <= 0.001) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    // 1. Optical Edge Refraction + Super Slight Soft Blur
    float2 edgeNormal = calcGlassNormal(px);
    float depthInside = max(-d, 0.0);

    float bevelWidth = 16.0 * gDpiScale;
    float edgeT = saturate(1.0 - depthInside / bevelWidth);
    float rimCurve = pow(edgeT, 2.0);

    float rimRefractPx  = 19.0 * gDpiScale * rimCurve;
    float bodyRefractPx = 2.4  * gDpiScale * saturate(1.0 - dot(normCenter, normCenter) * 0.35);
    float2 refractUV = (edgeNormal * rimRefractPx + normCenter * bodyRefractPx) / gCanvasSize;

    // Subtle natural prism dispersion right along the curved glass rim
    float chromatic = 0.11 * rimCurve;

    // 100% creamy Dual-Kawase frost in the interior (zero sharp text bloom/halo),
    // tapering down to crisp clear refraction (0.22) strictly along the curved glass rim
    float frostBlend = lerp(1.00, 0.22, pow(edgeT, 1.6));
    float3 refracted = sampleRefractedBackdrop(input.uv, refractUV, chromatic, frostBlend);

    // Subtle Apple/Acrylic saturation lift so frosted backdrop colors stay rich under dark glass
    if (gHasBackdrop >= 0.5) {
        float lumaSat = dot(refracted, float3(0.299, 0.587, 0.114));
        refracted = saturate(lerp(float3(lumaSat, lumaSat, lumaSat), refracted, 1.22));
    }

    // 2. Apple Top-to-Bottom Smoked Obsidian Vignette
    //    Full smoked obsidian from top (0%) to half (50%), then smoothly fades to clear liquid glass across bottom half (50% -> 100%)
    float smokeZone = 1.0 - smoothstep(0.50, 1.00, yFrac);
    float topSmoke = 0.86 * smokeZone;
    float edgeLift = pow(edgeT, 1.7) * lerp(0.05, 0.15, yFrac) * smokeZone;
    float smokeAmt = saturate(topSmoke - edgeLift);

    // Gently deepen over bright white backgrounds only inside the smoked zone (never in the clear bottom rim)
    float luma = dot(refracted, float3(0.299, 0.587, 0.114));
    smokeAmt = lerp(smokeAmt, min(0.94, smokeAmt + 0.08 * smokeZone), smoothstep(0.55, 0.92, luma));

    float3 obsidian = float3(0.012, 0.014, 0.020);
    float3 bodyCol = lerp(refracted, obsidian, smokeAmt);

    // 3. Delicate Apple Hairline Rim (quiet on top, fine refractive light-catch along bottom curve)
    float hairline = smoothstep(1.30 * gDpiScale, 0.0, abs(d + 0.55 * gDpiScale));
    float lowerCatch = smoothstep(-0.15, 0.85, edgeNormal.y);
    float sideCatch = pow(abs(edgeNormal.x), 2.0) * smoothstep(0.25, 0.95, yFrac) * 0.45;
    float rimStrength = lerp(0.055, 0.24, saturate(lowerCatch + sideCatch));
    float3 rimTint = lerp(float3(0.76, 0.80, 0.88), refracted * 0.65 + float3(0.55, 0.60, 0.68), 0.55);
    bodyCol += rimTint * hairline * rimStrength;

    // Invisible static micro-dither (smooth glossy liquid glass, zero 8-bit banding)
    float grain = (hash12(px) - 0.5) * 0.006;
    bodyCol = saturate(bodyCol + grain);

    // 4. Premultiplied Alpha Output (pure clear refracting glass, zero shadow)
    float outAlpha = saturate(pillMask * 0.99 * gOpacity);
    float3 premulRGB = bodyCol * outAlpha;
    return float4(premulRGB, outAlpha);
}
)HLSL" R"HLSL(
// -----------------------------------------------------------------------------
// Response Text Edge-Feather Blur + Floating Frosted Internal Command Pill
// Draws response text with subtle top/bottom blurred fade (no hard clip) AND
// composites the floating frosted command pill on top, blurring any scrolling
// response text passing behind it.
// -----------------------------------------------------------------------------
Texture2D gRcBackdropBlur  : register(t0);
Texture2D gRcResponseSharp : register(t1);
Texture2D gRcResponseBlur  : register(t2);

cbuffer ResponseCompParams : register(b0) {
    float2 gRcCanvasSize;
    float2 gRcPillCenter;
    float2 gRcPillHalfSize;
    float  gRcCornerRadius;
    float  gRcDpiScale;
    float2 gRcPill2Center;
    float2 gRcPill2HalfSize;
    float  gRcPill2CornerR;
    float  gRcPill2Opacity;
    float  gRcBottomWarp;
    float  gRcRespAlpha;
    float  gRcViewportTop;
    float  gRcViewportBottom;
    float  gRcHasBackdrop;
    float  gRcReveal;       // Eased top-down blur curtain progress [0..1]
    float  gRcRevealSpan;   // Final target viewport height in physical px
    float3 gRcPad3;
};

float calcRcOuterSDF(float2 px) {
    float2 p1 = px - gRcPillCenter;
    if (abs(gRcBottomWarp) > 0.01) {
        float xNorm = p1.x / max(gRcPillHalfSize.x, 1.0);
        float bow = saturate(1.0 - xNorm * xNorm);
        float bottomZone = smoothstep(-0.15, 0.95, p1.y / max(gRcPillHalfSize.y, 1.0));
        p1.y -= gRcBottomWarp * (bow * bow) * bottomZone;
    }
    float r1 = min(gRcCornerRadius, min(gRcPillHalfSize.x, gRcPillHalfSize.y));
    return sdRoundedBox(p1, gRcPillHalfSize, r1);
}

float4 PS_ResponseComposite(VSOut input) : SV_Target {
    float2 px = input.uv * gRcCanvasSize;
    float  dOuter = calcRcOuterSDF(px);
    float  aa = max(1.0, 1.15 * gRcDpiScale);
    float  outerMask = 1.0 - smoothstep(-aa * 0.65, aa * 0.65, dOuter);

    if (outerMask <= 0.001) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    // 1. Tight Top & Bottom Blurred Viewport Margins (keeps resting lines crisp, blurs overflow in margins)
    float topT = smoothstep(gRcViewportTop - 13.0 * gRcDpiScale, gRcViewportTop + 2.0 * gRcDpiScale, px.y);
    float botT = 1.0 - smoothstep(gRcViewportBottom - 2.0 * gRcDpiScale, gRcViewportBottom + 11.0 * gRcDpiScale, px.y);
    float edgeT = min(topT, botT);

    float blurToSharp = smoothstep(0.10, 0.90, edgeT);
    float edgeFade    = smoothstep(0.0, 0.65, edgeT);

    // 2. Top-Down Blur-to-Sharp Curtain Reveal (reuses existing offscreen layer + Kawase/Gaussian blur)
    float2 sampleUV = input.uv;
    float  revealMask = 1.0;
    if (gRcReveal < 0.999) {
        float spanH = max(gRcRevealSpan, max(gRcViewportBottom - gRcViewportTop, 40.0 * gRcDpiScale));
        float yNorm = saturate((px.y - gRcViewportTop) / spanH);

        // Curtain head sweeps -0.28 -> +1.52: fully hidden at 0.0, 100% sharp & settled at 1.0
        float head = -0.28 + gRcReveal * 1.80;
        revealMask = 1.0 - smoothstep(head - 0.28, head + 0.04, yNorm);

        // Unblur & upward settle trail distinctly behind alpha so lines appear soft, rise 15 DIP, then lock sharp
        float rowSharp = 1.0 - smoothstep(head - 0.46, head - 0.04, yNorm);
        blurToSharp = min(blurToSharp, rowSharp * rowSharp);

        float liftPx = (1.0 - rowSharp) * 15.0 * gRcDpiScale;
        sampleUV.y = clamp(input.uv.y - liftPx / max(gRcCanvasSize.y, 1.0), 0.0, 1.0);
    }

    float4 sharpTxt = gRcResponseSharp.Sample(gSampler, sampleUV);
    float4 blurTxt  = gRcResponseBlur.Sample(gSampler, sampleUV);
    float4 textCol  = lerp(blurTxt, sharpTxt, blurToSharp) * (edgeFade * revealMask * gRcRespAlpha);
    return textCol * outerMask;
}

// -----------------------------------------------------------------------------
// Floating Canvas-Refracting Command Pill
// Samples a snapshot of the finished response canvas (smoked obsidian glass +
// response text + cards) — NOT the raw desktop — so the pill genuinely refracts
// and blurs what sits beneath it on the canvas, with a soft contact shadow and
// whisper-thin specular arches at the bottom curved ends.
//   t0 = sharp canvas snapshot (premultiplied)
//   t1 = blurred canvas snapshot (premultiplied)
// -----------------------------------------------------------------------------
float4 PS_FloatingCommandPill(VSOut input) : SV_Target {
    if (gRcPill2Opacity <= 0.002 || gRcPill2HalfSize.x <= 0.5 || gRcPill2HalfSize.y <= 0.5) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float2 px = input.uv * gRcCanvasSize;
    float  dOuter = calcRcOuterSDF(px);
    float  aa = max(1.0, 1.15 * gRcDpiScale);
    float  outerMask = 1.0 - smoothstep(-aa * 0.65, aa * 0.65, dOuter);

    if (outerMask <= 0.001) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float2 p2 = px - gRcPill2Center;
    float  r2 = min(gRcPill2CornerR, min(gRcPill2HalfSize.x, gRcPill2HalfSize.y));
    float  d2 = sdRoundedBox(p2, gRcPill2HalfSize, r2);
    float  innerMask = (1.0 - smoothstep(-aa * 0.65, aa * 0.65, d2)) * gRcPill2Opacity;

    if (innerMask <= 0.002) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    // 1. Optical SDF edge refraction of the actual response canvas beneath the pill
    float  iEps = max(1.0, 1.10 * gRcDpiScale);
    float  idx = sdRoundedBox(p2 + float2(iEps, 0.0), gRcPill2HalfSize, r2)
               - sdRoundedBox(p2 - float2(iEps, 0.0), gRcPill2HalfSize, r2);
    float  idy = sdRoundedBox(p2 + float2(0.0, iEps), gRcPill2HalfSize, r2)
               - sdRoundedBox(p2 - float2(0.0, iEps), gRcPill2HalfSize, r2);
    float  ilen = length(float2(idx, idy));
    float2 iNormal = (ilen > 1e-5) ? (float2(idx, idy) / ilen) : float2(0.0, 0.0);

    float  iDepth = max(-d2, 0.0);
    float  iBevelW = 19.0 * gRcDpiScale;
    float  iEdgeT = saturate(1.0 - iDepth / iBevelW);
    float  iBevel = pow(iEdgeT, 2.0);
    float2 iNormCenter = p2 / max(gRcPill2HalfSize, float2(1.0, 1.0));

    float  rimRefractPx  = 15.5 * gRcDpiScale * iBevel;
    float  bodyRefractPx = 2.0  * gRcDpiScale * saturate(1.0 - dot(iNormCenter, iNormCenter) * 0.35);
    float2 iRefractUV = (iNormal * rimRefractPx + iNormCenter * bodyRefractPx) / gRcCanvasSize;
    float2 sampleUV = saturate(input.uv - iRefractUV);

    // Subtle natural prism dispersion right along the curved glass edge
    float  iChromatic = 0.11 * iBevel;
    float2 uvR = saturate(input.uv - iRefractUV * (1.0 + iChromatic));
    float2 uvG = sampleUV;
    float2 uvB = saturate(input.uv - iRefractUV * (1.0 - iChromatic));

    // Sample sharp refracted canvas (t0 = gRcBackdropBlur slot) & frosted canvas (t1 = gRcResponseSharp slot)
    float3 sharpCanvas = float3(
        gRcBackdropBlur.Sample(gSampler, uvR).r,
        gRcBackdropBlur.Sample(gSampler, uvG).g,
        gRcBackdropBlur.Sample(gSampler, uvB).b
    );

    float2 spread = (2.8 * gRcDpiScale) / gRcCanvasSize;
    float3 blurCenter = float3(
        gRcResponseSharp.Sample(gSampler, uvR).r,
        gRcResponseSharp.Sample(gSampler, uvG).g,
        gRcResponseSharp.Sample(gSampler, uvB).b
    );
    float3 blurCanvas = (
        blurCenter * 2.0 +
        gRcResponseSharp.Sample(gSampler, saturate(sampleUV + float2(spread.x, 0.0))).rgb +
        gRcResponseSharp.Sample(gSampler, saturate(sampleUV - float2(spread.x, 0.0))).rgb +
        gRcResponseSharp.Sample(gSampler, saturate(sampleUV + float2(0.0, spread.y))).rgb +
        gRcResponseSharp.Sample(gSampler, saturate(sampleUV - float2(0.0, spread.y))).rgb
    ) / 6.0;

    // Creamy frosted canvas in the center (0.90), crisp optical refraction right at the curved lip (0.18)
    float  frostBlend = lerp(0.90, 0.18, pow(iEdgeT, 1.7));
    float3 glassRGB = lerp(sharpCanvas, blurCanvas, frostBlend);

    // Whisper-subtle colorless glass lift so the hovering lens separates cleanly from the obsidian canvas
    glassRGB = saturate(glassRGB + float3(0.026, 0.026, 0.026));

    // 3. Delicate razor-thin specular arch strictly at the bottom-left & bottom-right curved ends
    float  iYFrac = saturate((p2.y + gRcPill2HalfSize.y) / max(gRcPill2HalfSize.y * 2.0, 1.0));
    float  lowerHalf = smoothstep(0.45, 0.96, iYFrac);
    float  curvedEnds = smoothstep(0.18, 0.78, abs(iNormal.x)) * smoothstep(-0.05, 0.85, iNormal.y);
    float  cornerSweep = smoothstep(0.62, 1.0, abs(iNormCenter.x)) * smoothstep(0.42, 0.98, iNormal.y) * 0.45;
    float  archMask = saturate((curvedEnds + cornerSweep) * lowerHalf);

    float  archRim  = smoothstep(0.75 * gRcDpiScale, 0.0, abs(d2 + 0.35 * gRcDpiScale));
    float  archKiss = exp(-iDepth / (2.2 * gRcDpiScale)) * 0.035;
    glassRGB += float3(0.92, 0.94, 0.98) * (archRim * 0.22 + archKiss) * archMask;
    glassRGB = saturate(glassRGB);

    float4 pillCol = float4(glassRGB * innerMask, innerMask);
    return pillCol * outerMask;
}

// -----------------------------------------------------------------------------
// Volumetric Blurry Audio-Reactive Gemini Live Bottom Glow
// Pure analytic Gaussian light field hugging the rounded pill's bottom curve
// (zero rigid polygon ribbons, zero banding, ~0.05ms GPU cost).
// Reacts smoothly to both User mic voice (sky-cyan) and AI voice (royal-blue/ice-white).
// -----------------------------------------------------------------------------
cbuffer LiveGlowParams : register(b0) {
    float2 gLgCanvasSize;
    float2 gLgPillCenter;
    float2 gLgPillHalfSize;
    float  gLgCornerR;
    float  gLgDpiScale;
    float  gLgTime;
    float  gLgAlpha;
    float  gLgUserLevel;
    float  gLgAiLevel;
    float  gLgClipTop;
    float  gLgClipBot;
    float  gLgSpread;       // Horizontal bloom from center [0..1] (1.0 for Input/Thinking)
    float  gLgHeightBoost;  // Elastic vertical bloom multiplier (1.0 resting, overshoots on enter)
    float  gLgGlowBandH;    // Physical px reference height for bottom glow band (<= pillH)
    float  gLgHoverAmt;     // Hover intensity on bottom glow region [0..1]
    float  gLgHoverXNorm;   // Cursor X normalized in [-1..1] across pill width
    float  gLgRippleAmt;    // Click / energy-handoff flash wave [0..1]
    float  gLgRippleXNorm;  // Origin X normalized in [-1..1] of click / hand-off ripple
    float3 gLgPad3;
};

float4 PS_GeminiLiveGlow(VSOut input) : SV_Target {
    if ((gLgAlpha <= 0.002 && gLgRippleAmt <= 0.005) || gLgPillHalfSize.x <= 1.0 || gLgPillHalfSize.y <= 1.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float2 px = input.uv * gLgCanvasSize;
    if (px.y < gLgClipTop || px.y > gLgClipBot) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float2 p = px - gLgPillCenter;
    float  r = min(gLgCornerR, min(gLgPillHalfSize.x, gLgPillHalfSize.y));
    float  d = sdRoundedBox(p, gLgPillHalfSize, r);
    float  aa = max(1.0, 1.15 * gLgDpiScale);
    float  pillMask = 1.0 - smoothstep(-aa * 0.65, aa * 0.65, d);
    if (pillMask <= 0.001) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    // Normalized pill coords: xNorm in [-1..1], yFromBottom = 0 at bottom edge -> 1 at top of glow band
    float  xNorm = p.x / max(gLgPillHalfSize.x, 1.0);
    float  bandH = max(gLgGlowBandH, 24.0 * gLgDpiScale);
    float  yFromBottom = saturate((gLgPillHalfSize.y - p.y) / bandH);
    if (yFromBottom >= 0.999 && gLgRippleAmt <= 0.005) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float  userLvl  = saturate(gLgUserLevel);
    float  aiLvl    = saturate(gLgAiLevel);
    float  hoverAmt = saturate(gLgHoverAmt);
    float  ripple   = saturate(gLgRippleAmt);
    float  spread   = clamp(gLgSpread, 0.14, 1.15);
    float  hBoost   = max(0.25, gLgHeightBoost);
    float  energy   = saturate(max(userLvl, aiLvl) + hoverAmt * 0.22 + ripple * 0.35);
    float  t        = gLgTime;

    // Horizontal bloom envelope: expands center -> edges on enter, condenses inward on exit
    float  absX = abs(xNorm);
    float  spreadMask = (spread >= 0.995) ? 1.0 : exp(-max(0.0, absX - spread * 0.82) * 4.4);

    // Gentle upward wrap near both rounded capsule corners (activates as spread reaches corners)
    float  cornerSpread = saturate((spread - 0.25) / 0.75);
    float  cornerWrap = pow(absX, 2.3) * (0.28 + 0.15 * energy) * cornerSpread;

    // Magnetic hover gently pulls organic lobes toward cursor X
    float  xDrift = xNorm - gLgHoverXNorm * (0.24 * hoverAmt);

    // Three softly drifting organic Gaussian light clouds along the bottom rim
    float  lobe1X = xDrift - (0.36 * sin(t * 1.15)) * min(spread, 1.0);
    float  lobe2X = xDrift + (0.42 * cos(t * 0.92 + 1.1)) * min(spread, 1.0);
    float  lobe3X = xDrift - (0.24 * sin(t * 1.75 - 0.8)) * min(spread, 1.0);

    float  waveDrift = 0.055 * sin(xNorm * 3.2 + t * 2.1)
                     + 0.035 * cos(xNorm * 5.4 - t * 2.7);
    float  yEff = max(0.0, yFromBottom - cornerWrap - waveDrift * (0.65 + 0.85 * energy));

    // Broad atmospheric blue halo (expands upward organically as user/AI speaks or springs open)
    float  sigmaWide = (0.34 + 0.24 * energy) * hBoost;
    float  haloY = exp(-(yEff * yEff) / max(sigmaWide * sigmaWide, 0.01));
    float  haloLobes = 0.68
                     + 0.22 * exp(-(lobe1X * lobe1X) / 0.38)
                     + 0.20 * exp(-(lobe2X * lobe2X) / 0.42);
    float  wideGlow = saturate(haloY * haloLobes) * spreadMask;

    // Mid diffused luminous cyan-blue body
    float  sigmaMid = (0.17 + 0.15 * energy) * hBoost;
    float  midY = exp(-(yEff * yEff) / max(sigmaMid * sigmaMid, 0.005));
    float  midLobes = 0.62
                    + 0.30 * exp(-(lobe2X * lobe2X) / 0.28)
                    + 0.24 * exp(-(lobe3X * lobe3X) / 0.22) * (0.55 + 0.65 * energy);
    float  midGlow = saturate(midY * midLobes) * spreadMask;

    // Soft bright ice-white core kissing the bottom edge (intensifies with voice)
    float  sigmaCore = (0.075 + 0.055 * energy) * hBoost;
    float  coreY = exp(-(yEff * yEff) / max(sigmaCore * sigmaCore, 0.002));
    float  coreGlow = saturate(coreY * (0.72 + 0.28 * exp(-(lobe1X * lobe1X) / 0.50))) * spreadMask;

    // Magnetic cursor highlight lobe when hovering the glowing bottom edge
    float  cursorGlow = 0.0;
    if (hoverAmt > 0.005) {
        float cdx = xNorm - gLgHoverXNorm;
        cursorGlow = exp(-(cdx * cdx) / 0.16) * exp(-(yFromBottom * yFromBottom) / 0.16) * (0.38 * hoverAmt);
    }

    // Subtle color personality:
    // - Idle: velvety Gemini royal blue -> soft sky cyan -> ice white
    // - User speaking: brighter crisp sky-cyan tint
    // - AI speaking: richer electric royal-blue / soft periwinkle-violet bloom
    float  aiBias = saturate(aiLvl / max(aiLvl + userLvl + 0.05, 0.05));
    float  userBias = saturate(userLvl / max(aiLvl + userLvl + 0.05, 0.05));

    float3 deepBlue = lerp(float3(0.08, 0.36, 0.98), float3(0.24, 0.34, 1.00), aiBias * 0.65);
    float3 midCyan  = lerp(float3(0.24, 0.64, 1.00), float3(0.32, 0.86, 1.00), userBias * 0.72);
    midCyan = lerp(midCyan, float3(0.46, 0.62, 1.00), aiBias * 0.45);
    float3 iceWhite = float3(0.88, 0.96, 1.00);

    float3 glowRGB = deepBlue * (wideGlow * (0.62 + 0.35 * energy))
                   + midCyan  * (midGlow  * (0.56 + 0.42 * energy))
                   + iceWhite * (coreGlow * (0.48 + 0.45 * energy) + cursorGlow * 0.85);

    float  glowAlpha = saturate((wideGlow * 0.56 + midGlow * 0.42 + coreGlow * 0.38 + cursorGlow * 0.45) * (0.82 + 0.26 * energy));
    glowAlpha *= gLgAlpha;

    // Click / energy-handoff chromatic ripple wave across the bottom horizon
    if (ripple > 0.005) {
        float invR = 1.0 - ripple;
        float rdx = (xNorm - gLgRippleXNorm) / (0.24 + invR * 1.35);
        float rdy = yFromBottom / (0.18 + invR * 0.55);
        float rWave = exp(-(rdx * rdx + rdy * rdy)) * (ripple * ripple);
        glowRGB += float3(0.76, 0.93, 1.00) * (rWave * 0.65);
        glowAlpha = saturate(glowAlpha + rWave * 0.52);
    }

    glowAlpha *= pillMask;

    // Micro-dither to keep smooth gradients completely free of 8-bit banding
    float grain = (hash12(px + gLgTime * 13.0) - 0.5) * 0.005;
    glowRGB = saturate(glowRGB + grain);

    return float4(glowRGB * glowAlpha, glowAlpha);
}
)HLSL";
