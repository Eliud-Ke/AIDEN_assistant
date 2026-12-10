#pragma once

// Embedded HLSL Shaders from DesktopWarp (c:\My Projects\Direct3d\shaders.hlsl)
// Full-Screen Inward Glass Stretch (Edges -> Center) -> Elastic Release Shockwave Ripple
// Compiled via D3DCompile (SM 5.0) at startup for single-binary deployment.

static const char* kWarpShadersHLSL = R"HLSL(
Texture2D    g_desktop : register(t0);
SamplerState g_sampler : register(s0);

cbuffer WarpParams : register(b0)
{
    float  g_aspect;        // width / height
    float  g_pullDepth;     // + = concave inward stretch / dip, - = rebound overshoot
    float  g_edgeWave;      // 0..1 wave sweeping inward from screen edges to center
    float  g_rippleRadius;  // outward shockwave radius on release

    float  g_rippleAmp;     // release ripple amplitude
    float  g_rippleWidth;   // Gaussian envelope width of ripple wave packet
    float  g_rippleFreq;    // spatial frequency of ripples
    float  g_overallEnv;    // master smooth envelope (0 at idle, 1 active)

    float2 g_originUV;      // screen UV center for localized sleep dip & waves
    float2 g_pad;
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

    float2 aspectScale = float2(g_aspect, 1.0);
    float2 p   = (uv - 0.5) * aspectScale;
    float  r   = length(p);
    float2 dir = (r > 1e-5) ? (p / r) : float2(0.0, 0.0);

    // 1. Full-Screen Concave Inward Stretch (Edges -> Center)
    float2 e   = (uv - 0.5) * 2.0;
    float2 e2  = e * e;
    float2 e4  = e2 * e2;

    float edgeDist = saturate(pow(pow(abs(e.x), 3.0) + pow(abs(e.y), 3.0), 1.0 / 3.0));

    float waveFront = 1.0 - g_edgeWave * 1.45;
    float waveMask  = smoothstep(waveFront - 0.35, waveFront + 0.20, edgeDist);

    float bx2 = saturate(1.0 - e2.x);
    float by2 = saturate(1.0 - e2.y);
    float w2  = bx2 * by2;

    float bx4 = saturate(1.0 - e4.x);
    float by4 = saturate(1.0 - e4.y);
    float w4  = bx4 * by4;

    float pullH = -g_pullDepth * (0.42 * w2 * w2 + 0.58 * w4 * w4) * waveMask;

    float dw2_dx = -2.0 * e.x * by2;
    float dw2_dy = -2.0 * e.y * bx2;

    float dw4_dx = -4.0 * (e2.x * e.x) * by4;
    float dw4_dy = -4.0 * (e2.y * e.y) * bx4;

    float2 pullGrad = -g_pullDepth * float2(
        0.84 * w2 * dw2_dx + 1.16 * w4 * dw4_dx,
        0.84 * w2 * dw2_dy + 1.16 * w4 * dw4_dy
    ) * (1.15 * waveMask);

    // 2. Elastic Release Shockwave Ripple (Center -> Edges)
    float ripH     = 0.0;
    float ripSlope = 0.0;

    if (g_rippleAmp > 1e-5)
    {
        float centerMask = smoothstep(0.0, 0.045, r);

        float d     = r - g_rippleRadius;
        float invW2 = 1.0 / (g_rippleWidth * g_rippleWidth);
        float env   = exp(-0.5 * d * d * invW2);

        float phase = g_rippleFreq * d;
        float s     = sin(phase);
        float c     = cos(phase);

        ripH     += g_rippleAmp * env * c * centerMask;
        ripSlope += g_rippleAmp * env * (-g_rippleFreq * s - d * invW2 * c) * centerMask;

        float echoMix = smoothstep(12.0, 22.0, g_rippleFreq);
        if (echoMix > 1e-3)
        {
            float d2     = r - (g_rippleRadius * 0.72);
            float w2r    = g_rippleWidth * 1.25;
            float invW2b = 1.0 / (w2r * w2r);
            float env2   = exp(-0.5 * d2 * d2 * invW2b);
            float f2     = g_rippleFreq * 1.25;
            float p2     = f2 * d2;
            float s2     = sin(p2);
            float c2     = cos(p2);

            float amp2   = g_rippleAmp * 0.35 * echoMix;
            ripH     += amp2 * env2 * c2 * centerMask;
            ripSlope += amp2 * env2 * (-f2 * s2 - d2 * invW2b * c2) * centerMask;
        }
    }

    float  totalH    = (pullH + ripH) * g_overallEnv;
    float2 totalGrad = (pullGrad + dir * ripSlope) * g_overallEnv;

    // 3. 3D Curved-Glass Normal & Snell Refraction
    float3 N = normalize(float3(-totalGrad.x, -totalGrad.y, 1.0));

    float  thickness = 0.165 + 0.12 * abs(totalH);
    float2 refractUV = (-N.xy * thickness) / float2(lerp(1.0, g_aspect, 0.45), 1.0);
    refractUV        = ClampRefractToBorders(uv, refractUV);

    // 4. Chromatic Dispersion (Optical Glass Prism RGB Split)
    float2 uvR = uv + refractUV * 0.935;
    float2 uvG = uv + refractUV * 1.000;
    float2 uvB = uv + refractUV * 1.070;

    float rCol = g_desktop.Sample(g_sampler, uvR).r;
    float gCol = g_desktop.Sample(g_sampler, uvG).g;
    float bCol = g_desktop.Sample(g_sampler, uvB).b;
    float3 color = float3(rCol, gCol, bCol);

    // 5. Crisp Glass Optics: Specular Glints & Fresnel Edge Sheen
    float tilt     = length(N.xy);
    float tiltMask = smoothstep(0.0, 0.055, tilt);

    float3 V  = float3(0.0, 0.0, 1.0);
    float3 L1 = normalize(float3(-0.48, -0.58, 0.66));
    float3 L2 = normalize(float3( 0.55,  0.42, 0.72));
    float3 H1 = normalize(L1 + V);
    float3 H2 = normalize(L2 + V);

    float spec1   = pow(saturate(dot(N, H1)), 84.0) * 0.54;
    float spec2   = pow(saturate(dot(N, H2)), 42.0) * 0.22;
    float fresnel = pow(saturate(1.0 - N.z), 1.65) * 0.38;

    float3 glassLight = float3(0.92, 0.97, 1.0) * (spec1 + spec2)
                      + float3(0.86, 0.94, 1.0) * (fresnel * 0.58);

    color += glassLight * tiltMask;

    float rimShadow = saturate(1.0 - fresnel * 0.16 * tiltMask);
    color *= rimShadow;

    return float4(saturate(color), 1.0);
}

// Subtle Localized Dip -> Gentle Damped Ripples (Sleep / Minimize, fades out well before screen edges)
float4 PS_SleepDip(VSOut input) : SV_TARGET
{
    float2 uv = input.uv;

    if (g_overallEnv <= 1e-4)
    {
        return float4(g_desktop.Sample(g_sampler, uv).rgb, 1.0);
    }

    float2 p   = (uv - g_originUV) * float2(g_aspect, 1.0);
    float  r   = length(p);
    float2 dir = (r > 1e-5) ? (p / r) : float2(0.0, 0.0);

    // Strictly contain the whole exit effect within a tight local halo around the vanishing point
    float localMask = 1.0 - smoothstep(0.14, 0.38, r);
    if (localMask <= 1e-4)
    {
        return float4(g_desktop.Sample(g_sampler, uv).rgb, 1.0);
    }

    // 1. Subtle localized glass dip right where the pill collapses & vanishes
    float sigma = 0.115;
    float invS2 = 1.0 / (sigma * sigma);
    float gauss = exp(-0.5 * (r * r) * invS2);

    float  dipH    = -g_pullDepth * gauss;
    float2 dipGrad = dir * (g_pullDepth * (r * invS2) * gauss);

    // 2. Gentle damped ripples released locally as the dip snaps back
    float ripH     = 0.0;
    float ripSlope = 0.0;

    if (g_rippleAmp > 1e-5)
    {
        float centerMask = smoothstep(0.0, 0.022, r);
        float ampMask    = centerMask * localMask;

        float d     = r - g_rippleRadius;
        float invW2 = 1.0 / (g_rippleWidth * g_rippleWidth);
        float env   = exp(-0.5 * d * d * invW2);

        float phase = g_rippleFreq * d;
        float s     = sin(phase);
        float c     = cos(phase);

        ripH     += g_rippleAmp * env * c * ampMask;
        ripSlope += g_rippleAmp * env * (-g_rippleFreq * s - d * invW2 * c) * ampMask;

        // Soft trailing ripple ring
        float d2     = r - (g_rippleRadius * 0.62);
        float w2r    = g_rippleWidth * 1.15;
        float invW2b = 1.0 / (w2r * w2r);
        float env2   = exp(-0.5 * d2 * d2 * invW2b);
        float f2     = g_rippleFreq * 1.28;
        float p2     = f2 * d2;
        float amp2   = g_rippleAmp * 0.35;

        ripH     += amp2 * env2 * cos(p2) * ampMask;
        ripSlope += amp2 * env2 * (-f2 * sin(p2) - d2 * invW2b * cos(p2)) * ampMask;
    }

    float  totalH    = (dipH + ripH) * g_overallEnv * localMask;
    float2 totalGrad = (dipGrad + dir * ripSlope) * g_overallEnv * localMask;

    // 3. Subtle curved-glass refraction & delicate RGB split
    float3 N = normalize(float3(-totalGrad.x, -totalGrad.y, 1.0));
    float  thickness = 0.095 + 0.070 * abs(totalH);
    float2 refractUV = (-N.xy * thickness) / float2(lerp(1.0, g_aspect, 0.45), 1.0);
    refractUV        = ClampRefractToBorders(uv, refractUV);

    float2 uvR = uv + refractUV * 0.955;
    float2 uvG = uv + refractUV * 1.000;
    float2 uvB = uv + refractUV * 1.045;

    float3 color = float3(
        g_desktop.Sample(g_sampler, uvR).r,
        g_desktop.Sample(g_sampler, uvG).g,
        g_desktop.Sample(g_sampler, uvB).b
    );

    // 4. Whisper-light glass specular highlight & Fresnel rim
    float tilt     = length(N.xy);
    float tiltMask = smoothstep(0.0, 0.035, tilt);

    float3 V  = float3(0.0, 0.0, 1.0);
    float3 L1 = normalize(float3(-0.48, -0.58, 0.66));
    float3 L2 = normalize(float3( 0.55,  0.42, 0.72));
    float3 H1 = normalize(L1 + V);
    float3 H2 = normalize(L2 + V);

    float spec1   = pow(saturate(dot(N, H1)), 84.0) * 0.28;
    float spec2   = pow(saturate(dot(N, H2)), 42.0) * 0.12;
    float fresnel = pow(saturate(1.0 - N.z), 1.65) * 0.20;

    float3 glassLight = float3(0.92, 0.97, 1.0) * (spec1 + spec2)
                      + float3(0.86, 0.94, 1.0) * (fresnel * 0.45);

    color += glassLight * tiltMask;
    color *= saturate(1.0 - fresnel * 0.10 * tiltMask);

    return float4(saturate(color), 1.0);
}
)HLSL";
