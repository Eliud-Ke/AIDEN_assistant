#pragma once

// Embedded HLSL Shaders for AIDEN Screenshot Glass Warp (Inverted Wake Choreography)
// Phase 1: Pulls the desktop glass smoothly INWARDS (center-out shutter pinch)
// Phase 2: Stretches OUTWARDS into an elastic convex refracting glass swell, then settles 1:1.
// Runs on a WDA_EXCLUDEFROMCAPTURE overlay so captured screenshots remain 100% clean.

static const char* kCaptureFxShadersHLSL = R"HLSL(
Texture2D    g_desktop : register(t0);
SamplerState g_sampler : register(s0);

cbuffer CaptureFxParams : register(b0)
{
    float g_aspect;        // monitor width / height
    float g_pullDepth;     // + = pulls inward, - = stretches outward (convex swell)
    float g_centerWave;    // 0..1 wave sweeping outward from center -> edges
    float g_overallEnv;    // master smooth envelope (0 at rest, 1 active)
};

struct VSOut
{
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID)
{
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv  = uv;
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

float2 ClampRefractToBorders(float2 uv, float2 offset)
{
    if (offset.x > 0.0)
    {
        float lim = max((1.0 - uv.x) * 0.92, 1e-4);
        offset.x = lim * tanh(offset.x / lim);
    }
    else if (offset.x < 0.0)
    {
        float lim = max(uv.x * 0.92, 1e-4);
        offset.x = -lim * tanh((-offset.x) / lim);
    }

    if (offset.y > 0.0)
    {
        float lim = max((1.0 - uv.y) * 0.92, 1e-4);
        offset.y = lim * tanh(offset.y / lim);
    }
    else if (offset.y < 0.0)
    {
        float lim = max(uv.y * 0.92, 1e-4);
        offset.y = -lim * tanh((-offset.y) / lim);
    }

    return offset;
}

float4 PSMain(VSOut input) : SV_TARGET
{
    float2 uv = input.uv;

    if (g_overallEnv <= 1e-4)
    {
        return float4(g_desktop.Sample(g_sampler, uv).rgb, 1.0);
    }

    // Normalized [-1, 1] screen coordinates
    float2 e   = (uv - 0.5) * 2.0;
    float2 e2  = e * e;
    float2 e4  = e2 * e2;

    // Rounded superellipse distance: 0 at center, ~1 at edges & corners
    float edgeDist = saturate(pow(pow(abs(e.x), 3.0) + pow(abs(e.y), 3.0), 1.0 / 3.0));

    // Inverted wavefront: expands OUTWARD from center (0.0) -> edges (1.0)
    float waveFront = g_centerWave * 1.45;
    float waveMask  = 1.0 - smoothstep(waveFront - 0.35, waveFront + 0.15, edgeDist);

    // Smooth dome/funnel basis anchored cleanly at screen bezel (zero edge tearing)
    float bx2 = saturate(1.0 - e2.x);
    float by2 = saturate(1.0 - e2.y);
    float w2  = bx2 * by2;

    float bx4 = saturate(1.0 - e4.x);
    float by4 = saturate(1.0 - e4.y);
    float w4  = bx4 * by4;

    float totalH = -g_pullDepth * (0.45 * w2 * w2 + 0.55 * w4 * w4) * waveMask * g_overallEnv;

    float dw2_dx = -2.0 * e.x * by2;
    float dw2_dy = -2.0 * e.y * bx2;

    float dw4_dx = -4.0 * (e2.x * e.x) * by4;
    float dw4_dy = -4.0 * (e2.y * e.y) * bx4;

    float2 totalGrad = -g_pullDepth * float2(
        0.90 * w2 * dw2_dx + 1.10 * w4 * dw4_dx,
        0.90 * w2 * dw2_dy + 1.10 * w4 * dw4_dy
    ) * (1.20 * waveMask * g_overallEnv);

    // 3D Curved-Glass Normal & Snell Refraction
    // +pullDepth -> pulls desktop INWARD toward center
    // -pullDepth -> stretches desktop OUTWARD toward edges (convex lens swell)
    float3 N = normalize(float3(-totalGrad.x, -totalGrad.y, 1.0));

    float  thickness = 0.17 + 0.13 * abs(totalH);
    float2 refractUV = (-N.xy * thickness) / float2(lerp(1.0, g_aspect, 0.45), 1.0);
    refractUV        = ClampRefractToBorders(uv, refractUV);

    // Optical RGB Chromatic Dispersion
    float2 uvR = uv + refractUV * 0.930;
    float2 uvG = uv + refractUV * 1.000;
    float2 uvB = uv + refractUV * 1.075;

    float rCol = g_desktop.Sample(g_sampler, uvR).r;
    float gCol = g_desktop.Sample(g_sampler, uvG).g;
    float bCol = g_desktop.Sample(g_sampler, uvB).b;
    float3 color = float3(rCol, gCol, bCol);

    // Bright glass optics: specular glints & Fresnel sheen during inward pull + outward stretch
    float tilt     = length(N.xy);
    float tiltMask = smoothstep(0.0, 0.045, tilt);

    float3 V  = float3(0.0, 0.0, 1.0);
    float3 L1 = normalize(float3( 0.46, -0.58, 0.67));
    float3 L2 = normalize(float3(-0.52,  0.44, 0.73));
    float3 H1 = normalize(L1 + V);
    float3 H2 = normalize(L2 + V);

    float spec1   = pow(saturate(dot(N, H1)), 72.0) * 0.50;
    float spec2   = pow(saturate(dot(N, H2)), 36.0) * 0.22;
    float fresnel = pow(saturate(1.0 - N.z), 1.55) * 0.42;

    // Extra luminous flash lift right as it stretches outward (-g_pullDepth)
    float stretchBright = saturate(-g_pullDepth) * 0.22 * (w2 * 0.6 + 0.4);

    float3 glassLight = float3(0.94, 0.98, 1.0) * (spec1 + spec2 + stretchBright)
                      + float3(0.75, 0.92, 1.0) * (fresnel * 0.62);

    color += glassLight * tiltMask;

    return float4(saturate(color), 1.0);
}
)HLSL";
