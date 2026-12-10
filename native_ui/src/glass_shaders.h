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

    float bevelWidth = 24.0 * gDpiScale;
    float edgeT = saturate(1.0 - depthInside / bevelWidth);
    float rimCurve = pow(edgeT, 2.0);

    float rimRefractPx  = 19.0 * gDpiScale * rimCurve;
    float bodyRefractPx = 2.4  * gDpiScale * saturate(1.0 - dot(normCenter, normCenter) * 0.35);
    float2 refractUV = (edgeNormal * rimRefractPx + normCenter * bodyRefractPx) / gCanvasSize;

    // Subtle natural prism dispersion right along the curved glass rim
    float chromatic = 0.11 * rimCurve;

    // Strong smooth blur in the interior (0.90) for effortless text readability,
    // tapering down to crisp clear refraction (0.14) at the curved glass rim
    float frostBlend = lerp(0.90, 0.14, pow(edgeT, 1.6));
    float3 refracted = sampleRefractedBackdrop(input.uv, refractUV, chromatic, frostBlend);

    // 2. Apple Top-to-Bottom Smoked Obsidian Vignette
    //    yFrac = 0.0 at top edge (smoked dark obsidian), 1.0 at bottom edge (translucent glass)
    float topSmoke = lerp(0.86, 0.38, smoothstep(0.06, 0.94, yFrac));
    float edgeLift = pow(edgeT, 1.7) * lerp(0.06, 0.18, yFrac);
    float smokeAmt = saturate(topSmoke - edgeLift);

    // Gently deepen over bright white backgrounds so white text stays effortless to read
    float luma = dot(refracted, float3(0.299, 0.587, 0.114));
    smokeAmt = lerp(smokeAmt, min(0.90, smokeAmt + 0.14), smoothstep(0.50, 0.92, luma));

    float3 obsidian = float3(0.012, 0.014, 0.020);
    float3 bodyCol = lerp(refracted, obsidian, smokeAmt);

    // 3. Delicate Apple Hairline Rim (quiet on top, fine refractive light-catch along bottom curve)
    float hairline = smoothstep(1.30 * gDpiScale, 0.0, abs(d + 0.55 * gDpiScale));
    float lowerCatch = smoothstep(-0.15, 0.85, edgeNormal.y);
    float sideCatch = pow(abs(edgeNormal.x), 2.0) * smoothstep(0.25, 0.95, yFrac) * 0.45;
    float rimStrength = lerp(0.055, 0.24, saturate(lowerCatch + sideCatch));
    float3 rimTint = lerp(float3(0.76, 0.80, 0.88), refracted * 0.65 + float3(0.55, 0.60, 0.68), 0.55);
    bodyCol += rimTint * hairline * rimStrength;

    // Static subtle micro-dither to prevent 8-bit banding in the vignette
    float grain = (hash12(px) - 0.5) * 0.006;
    bodyCol = saturate(bodyCol + grain);

    // 4. Premultiplied Alpha Output (pure clear refracting glass, zero shadow)
    float outAlpha = saturate(pillMask * 0.99 * gOpacity);
    float3 premulRGB = bodyCol * outAlpha;
    return float4(premulRGB, outAlpha);
}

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
    float  gRcPad;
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

    float4 sharpTxt = gRcResponseSharp.Sample(gSampler, input.uv);
    float4 blurTxt  = gRcResponseBlur.Sample(gSampler, input.uv);
    float4 textCol  = lerp(blurTxt, sharpTxt, blurToSharp) * (edgeFade * gRcRespAlpha);

    if (gRcPill2Opacity <= 0.002 || gRcPill2HalfSize.x <= 0.5 || gRcPill2HalfSize.y <= 0.5) {
        return textCol * outerMask;
    }

    // 2. Floating Internal Frosted Glass Command Pill (zero drop shadow, pure frosted glass over text)
    float2 p2 = px - gRcPill2Center;
    float  r2 = min(gRcPill2CornerR, min(gRcPill2HalfSize.x, gRcPill2HalfSize.y));
    float  d2 = sdRoundedBox(p2, gRcPill2HalfSize, r2);
    float  innerMask = (1.0 - smoothstep(-aa * 0.65, aa * 0.65, d2)) * gRcPill2Opacity;

    if (innerMask <= 0.002) {
        return textCol * outerMask;
    }

    // Refracted & blurred glass interior of the floating pill:
    // blurs BOTH the desktop behind AND the scrolling response text passing beneath it!
    float iEps = max(1.0, 1.15 * gRcDpiScale);
    float idx = sdRoundedBox(p2 + float2(iEps, 0.0), gRcPill2HalfSize, r2) - sdRoundedBox(p2 - float2(iEps, 0.0), gRcPill2HalfSize, r2);
    float idy = sdRoundedBox(p2 + float2(0.0, iEps), gRcPill2HalfSize, r2) - sdRoundedBox(p2 - float2(0.0, iEps), gRcPill2HalfSize, r2);
    float ilen = length(float2(idx, idy));
    float2 iNormal = (ilen > 1e-5) ? (float2(idx, idy) / ilen) : float2(0.0, 0.0);

    float iDepth = max(-d2, 0.0);
    float iEdgeT = saturate(1.0 - iDepth / (15.0 * gRcDpiScale));
    float iBevel = pow(iEdgeT, 2.0);
    float2 iRefractUV = (iNormal * (8.5 * gRcDpiScale * iBevel)) / gRcCanvasSize;
    float2 sampleUV = saturate(input.uv - iRefractUV);

    float3 bgBlur = (gRcHasBackdrop >= 0.5)
        ? gRcBackdropBlur.Sample(gSampler, sampleUV).rgb
        : float3(0.06, 0.07, 0.10);

    // Extra soft blur sampling of the scrolling response text behind the floating pill
    float2 txtSpread = (3.5 * gRcDpiScale) / gRcCanvasSize;
    float4 behindTxt = (
        gRcResponseBlur.Sample(gSampler, sampleUV) * 2.0 +
        gRcResponseBlur.Sample(gSampler, saturate(sampleUV + float2(txtSpread.x, 0.0))) +
        gRcResponseBlur.Sample(gSampler, saturate(sampleUV - float2(txtSpread.x, 0.0))) +
        gRcResponseBlur.Sample(gSampler, saturate(sampleUV + float2(0.0, txtSpread.y))) +
        gRcResponseBlur.Sample(gSampler, saturate(sampleUV - float2(0.0, txtSpread.y)))
    ) / 6.0;
    behindTxt *= gRcRespAlpha;

    // Composite blurred desktop -> subtle dark frosted tint (no vignette) -> blurred scrolling text behind pill
    float bgLuma = dot(bgBlur, float3(0.299, 0.587, 0.114));
    float frostTintAmt = lerp(0.32, 0.52, smoothstep(0.45, 0.90, bgLuma));
    float3 frostBase = lerp(bgBlur, float3(0.04, 0.05, 0.075), frostTintAmt);
    float3 frostWithText = frostBase * (1.0 - behindTxt.a * 0.72) + behindTxt.rgb * 0.72;
    // Slight frosted glass veil over the blurred text behind it so foreground prompt stays crisp
    float3 floatingGlass = lerp(frostWithText, float3(0.055, 0.065, 0.095), 0.34);

    // Delicate refractive floating glass rim
    float iHairline = smoothstep(1.30 * gRcDpiScale, 0.0, abs(d2 + 0.5 * gRcDpiScale));
    float upperSheen = smoothstep(0.4, -0.9, iNormal.y) * 0.16 + 0.12;
    floatingGlass += float3(0.84, 0.89, 0.96) * iHairline * upperSheen;
    floatingGlass = saturate(floatingGlass);

    float4 overCol = float4(floatingGlass * innerMask, innerMask);
    float4 combined = overCol + textCol * (1.0 - innerMask);
    return combined * outerMask;
}
)HLSL";
