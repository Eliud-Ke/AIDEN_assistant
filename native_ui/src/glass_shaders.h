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
// Dual-Kawase Blur (Downsample + Upsample)
// -----------------------------------------------------------------------------
Texture2D gBlurInput : register(t0);

cbuffer BlurParams : register(b0) {
    float2 gTexelSize;
    float  gBlurOffset;
    float  gBlurPad;
};

float4 PS_KawaseDown(VSOut input) : SV_Target {
    float2 uv = input.uv;
    float2 hp = gTexelSize * gBlurOffset;

    float4 sum = gBlurInput.Sample(gSampler, uv) * 4.0;
    sum += gBlurInput.Sample(gSampler, uv - hp);
    sum += gBlurInput.Sample(gSampler, uv + hp);
    sum += gBlurInput.Sample(gSampler, uv + float2(hp.x, -hp.y));
    sum += gBlurInput.Sample(gSampler, uv - float2(hp.x, -hp.y));
    return sum * 0.125;
}

float4 PS_KawaseUp(VSOut input) : SV_Target {
    float2 uv = input.uv;
    float2 hp = gTexelSize * gBlurOffset;

    float4 sum = 0.0;
    sum += gBlurInput.Sample(gSampler, uv + float2(-hp.x * 2.0, 0.0));
    sum += gBlurInput.Sample(gSampler, uv + float2(-hp.x,  hp.y)) * 2.0;
    sum += gBlurInput.Sample(gSampler, uv + float2( 0.0,   hp.y * 2.0));
    sum += gBlurInput.Sample(gSampler, uv + float2( hp.x,  hp.y)) * 2.0;
    sum += gBlurInput.Sample(gSampler, uv + float2( hp.x * 2.0, 0.0));
    sum += gBlurInput.Sample(gSampler, uv + float2( hp.x, -hp.y)) * 2.0;
    sum += gBlurInput.Sample(gSampler, uv + float2( 0.0,  -hp.y * 2.0));
    sum += gBlurInput.Sample(gSampler, uv + float2(-hp.x, -hp.y)) * 2.0;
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
    float2 gPillCenter;     // Physical pixel center of glass pill
    float2 gPillHalfSize;   // Physical pixel half-width, half-height
    float  gCornerRadius;   // Physical pixel corner radius
    float  gOpacity;        // Master bloom opacity [0..1]
    float  gTime;           // Reserved
    float  gThinking;       // Reserved
    float  gHasBackdrop;    // 1.0 if real desktop capture texture is valid, else 0.0
    float  gDpiScale;       // Display DPI scale factor
};

float sdRoundedBox(float2 p, float2 b, float r) {
    float2 q = abs(p) - b + float2(r, r);
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;
}

float2 calcRoundedBoxNormal(float2 p, float2 b, float r) {
    float eps = max(1.0, 1.25 * gDpiScale);
    float dx = sdRoundedBox(p + float2(eps, 0.0), b, r) - sdRoundedBox(p - float2(eps, 0.0), b, r);
    float dy = sdRoundedBox(p + float2(0.0, eps), b, r) - sdRoundedBox(p - float2(0.0, eps), b, r);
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
    float2 p  = px - gPillCenter;
    float  r  = min(gCornerRadius, min(gPillHalfSize.x, gPillHalfSize.y));
    float  d  = sdRoundedBox(p, gPillHalfSize, r);

    // Anti-aliased pill silhouette (zero drop shadow)
    float aa = max(1.0, 1.15 * gDpiScale);
    float pillMask = 1.0 - smoothstep(-aa * 0.65, aa * 0.65, d);

    if (pillMask <= 0.001) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    // 1. Optical Edge Refraction + Super Slight Soft Blur
    float2 edgeNormal = calcRoundedBoxNormal(p, gPillHalfSize, r);
    float depthInside = max(-d, 0.0);

    float bevelWidth = 24.0 * gDpiScale;
    float edgeT = saturate(1.0 - depthInside / bevelWidth);
    float rimCurve = pow(edgeT, 2.0);

    float2 normCenter = p / max(gPillHalfSize, float2(1.0, 1.0));
    float rimRefractPx  = 19.0 * gDpiScale * rimCurve;
    float bodyRefractPx = 2.4  * gDpiScale * saturate(1.0 - dot(normCenter, normCenter) * 0.35);
    float2 refractUV = (edgeNormal * rimRefractPx + normCenter * bodyRefractPx) / gCanvasSize;

    // Subtle natural prism dispersion right along the curved glass rim
    float chromatic = 0.11 * rimCurve;

    // Super slight blur in the interior (0.58) so background text doesn't clash with foreground text,
    // tapering down to crisp clear refraction (0.08) at the curved edge
    float frostBlend = lerp(0.58, 0.08, pow(edgeT, 1.5));
    float3 refracted = sampleRefractedBackdrop(input.uv, refractUV, chromatic, frostBlend);

    // 2. Apple Top-to-Bottom Smoked Obsidian Vignette
    //    yFrac = 0.0 at top edge (smoked dark obsidian), 1.0 at bottom edge (translucent glass)
    float yFrac = saturate((p.y + gPillHalfSize.y) / max(gPillHalfSize.y * 2.0, 1.0));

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
)HLSL";
