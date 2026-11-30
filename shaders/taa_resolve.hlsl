// taa_resolve.hlsl - Reference-Grade Temporal Anti-Aliasing Resolve Compute Shader (SM 5.0)
// Features:
//  - Reversed-Z 3x3 closest-depth velocity dilation (sharp foreground silhouettes)
//  - HDR-safe tonemapped 5-tap Catmull-Rom bicubic history sampling (zero dark headlight halos)
//  - Rounded 3x3 (Cross + Box) neighborhood + Karis-weighted YCoCg variance clipping
//  - Geometric depth disocclusion rejection (eliminates trails behind cars, poles, and peds)
//  - Disocclusion-gated Anti-Flicker luma stabilization (calm fences, wires, wet asphalt)
//  - Jitter-free clamped Catmull-Rom unjittering on high-alpha reactive/disoccluded/reset frames
//  - 6 Debug Views: 0=Off, 1=Motion, 2=Disocclusion, 3=Reactive, 4=History, 5=JitterOnly

cbuffer TaaParams : register(b0)
{
    float2 g_RenderSize;
    float2 g_InvRenderSize;
    float2 g_JitterPx;
    float  g_Strength;      // Temporal accumulation stability [0.50 .. 0.97], default 0.90
    float  g_AntiGhost;     // Clamping & disocclusion strictness [0.00 .. 1.00], default 0.50
    float  g_AntiFlicker;   // High-contrast shimmer damping [0.00 .. 1.00], default 0.45
    uint   g_Reset;
    uint   g_DebugView;     // 0=Off, 1=Motion, 2=Disocclusion, 3=Reactive, 4=History, 5=JitterOnly
    uint   g_AuxFlags;      // bit 0 = reactive mask enabled, bit 1 = depth disocclusion enabled
};

Texture2D<float4>   g_Color    : register(t0);
Texture2D<float4>   g_History  : register(t1);
Texture2D<float2>   g_Motion   : register(t2);
Texture2D<float>    g_Depth    : register(t3);
Texture2D<float>    g_Reactive : register(t4);
Texture2D<float>    g_Disocc   : register(t5);
SamplerState        g_Linear   : register(s0);

RWTexture2D<float4> g_Output   : register(u0);

float3 RGBToYCoCg(float3 c)
{
    float Co = c.r - c.b;
    float t  = c.b + Co * 0.5f;
    float Cg = c.g - t;
    float Y  = t + Cg * 0.5f;
    return float3(Y, Co, Cg);
}

float3 YCoCgToRGB(float3 c)
{
    float t = c.x - c.z * 0.5f;
    float g = c.z + t;
    float b = t - c.y * 0.5f;
    float r = b + c.y;
    return max(float3(r, g, b), 0.0f);
}

float3 SanitizeHDR(float3 c)
{
    uint3 bits = asuint(c);
    bool3 ok = (bits & 0x7F800000u) != 0x7F800000u;
    return float3(
        ok.r ? clamp(c.r, 0.0f, 65504.0f) : 0.0f,
        ok.g ? clamp(c.g, 0.0f, 65504.0f) : 0.0f,
        ok.b ? clamp(c.b, 0.0f, 65504.0f) : 0.0f);
}

float Luma(float3 c)
{
    return dot(c, float3(0.2126f, 0.7152f, 0.0722f));
}

float3 ToneMap(float3 c)
{
    float3 s = SanitizeHDR(c);
    float  m = max(s.r, max(s.g, s.b));
    return s / (1.0f + m);
}

float3 InvToneMap(float3 c)
{
    float m = max(c.r, max(c.g, c.b));
    return c / max(1.0f - m, 1e-4f);
}

float3 SampleTonemappedCatmullRom(Texture2D<float4> tex, float2 uv)
{
    float2 samplePos = uv * g_RenderSize;
    float2 texPos1   = floor(samplePos - 0.5f) + 0.5f;
    float2 f         = samplePos - texPos1;
    float2 f2        = f * f;
    float2 f3        = f2 * f;

    float2 w0 = f2 - 0.5f * (f3 + f);
    float2 w1 = 1.5f * f3 - 2.5f * f2 + 1.0f;
    float2 w3 = 0.5f * (f3 - f2);
    float2 w2 = 1.0f - w0 - w1 - w3;

    float2 w12      = w1 + w2;
    float2 offset12 = w2 / max(w12, 1e-5f);

    float2 texPos0  = (texPos1 - 1.0f) * g_InvRenderSize;
    float2 texPos3  = (texPos1 + 2.0f) * g_InvRenderSize;
    float2 texPos12 = (texPos1 + offset12) * g_InvRenderSize;

    float3 c0 = ToneMap(tex.SampleLevel(g_Linear, float2(texPos12.x, texPos0.y),  0).rgb);
    float3 c1 = ToneMap(tex.SampleLevel(g_Linear, float2(texPos0.x,  texPos12.y), 0).rgb);
    float3 c2 = ToneMap(tex.SampleLevel(g_Linear, float2(texPos12.x, texPos12.y), 0).rgb);
    float3 c3 = ToneMap(tex.SampleLevel(g_Linear, float2(texPos3.x,  texPos12.y), 0).rgb);
    float3 c4 = ToneMap(tex.SampleLevel(g_Linear, float2(texPos12.x, texPos3.y),  0).rgb);

    float3 result = c0 * (w12.x * w0.y) +
                    c1 * (w0.x  * w12.y) +
                    c2 * (w12.x * w12.y) +
                    c3 * (w3.x  * w12.y) +
                    c4 * (w12.x * w3.y);

    float totalW = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    result = result / max(totalW, 1e-5f);

    float3 mn = min(c2, min(min(c0, c1), min(c3, c4)));
    float3 mx = max(c2, max(max(c0, c1), max(c3, c4)));
    return clamp(result, mn, mx);
}

float3 ClipAABB(float3 aabbMin, float3 aabbMax, float3 center, float3 history)
{
    float3 pClip = 0.5f * (aabbMax + aabbMin);
    float3 eClip = 0.5f * (aabbMax - aabbMin) + 1e-5f;
    float3 vClip = history - pClip;
    float3 vUnit = vClip / eClip;
    float3 aUnit = abs(vUnit);
    float  maUnit = max(aUnit.x, max(aUnit.y, aUnit.z));
    if (maUnit > 1.0f)
        return pClip + vClip / maUnit;
    if (!(maUnit <= 1.0f))
        return center;
    return history;
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    uint2 px  = dtid.xy;
    uint2 dim = uint2(g_RenderSize);
    if (px.x >= dim.x || px.y >= dim.y)
        return;
    uint2 maxPx = dim - 1;

    float4 curSample = g_Color.Load(int3(px, 0));
    float3 curColor  = SanitizeHDR(curSample.rgb);
    float  reactive  = ((g_AuxFlags & 1u) != 0u) ? saturate(g_Reactive.Load(int3(px, 0))) : 0.0f;
    float  disocc    = ((g_AuxFlags & 2u) != 0u) ? saturate(g_Disocc.Load(int3(px, 0)))   : 0.0f;

    // Debug 1: Motion Vectors heatmap
    if (g_DebugView == 1u)
    {
        float2 mvPx0 = g_Motion.Load(int3(px, 0));
        float2 vis   = abs(mvPx0) * 0.05f;
        g_Output[px] = float4(saturate(vis.x), saturate(vis.y), saturate(length(mvPx0) * 0.02f), 1.0f);
        return;
    }

    // Debug 2: Geometric Depth Disocclusion map
    if (g_DebugView == 2u)
    {
        float3 base = curColor * 0.08f;
        float3 col  = lerp(float3(0.05f, 1.80f, 2.20f), float3(2.50f, 0.95f, 0.10f), disocc) * disocc;
        g_Output[px] = float4(base + col, 1.0f);
        return;
    }

    // Debug 3: Reactive Mask heatmap (crimson-magenta overlay on dimmed scene)
    if (g_DebugView == 3u)
    {
        float3 base = curColor * 0.05f;
        float3 col  = float3(2.8f, 0.25f, 0.95f) * reactive;
        g_Output[px] = float4(base + col, 1.0f);
        return;
    }

    // Debug 5: Jitter Only (raw jittered passthrough)
    if (g_DebugView == 5u)
    {
        g_Output[px] = float4(curColor, curSample.a);
        return;
    }

    float2 uv = (float2(px) + 0.5f) * g_InvRenderSize;

    if (g_Reset != 0u)
    {
        float3 unjitTM  = SampleTonemappedCatmullRom(g_Color, uv + g_JitterPx * g_InvRenderSize);
        float3 unjitRGB = clamp(InvToneMap(unjitTM), 0.0f, 65504.0f);
        g_Output[px] = float4(unjitRGB, curSample.a);
        return;
    }

    // 3x3 closest-depth velocity dilation (reversed-Z: larger depth = closer)
    float bestDepth = -1.0f;
    int2  bestPos   = int2(px);
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            int2  p = clamp(int2(px) + int2(dx, dy), int2(0, 0), int2(maxPx));
            float d = g_Depth.Load(int3(p, 0));
            if (d > bestDepth)
            {
                bestDepth = d;
                bestPos   = p;
            }
        }
    }

    float2 mvPx   = g_Motion.Load(int3(bestPos, 0));
    float2 mvUv   = mvPx * g_InvRenderSize;
    float2 prevUv = uv + mvUv;

    if (any(prevUv < 0.0f) || any(prevUv > 1.0f))
    {
        float3 unjitTM  = SampleTonemappedCatmullRom(g_Color, uv + g_JitterPx * g_InvRenderSize);
        float3 unjitRGB = clamp(InvToneMap(unjitTM), 0.0f, 65504.0f);
        g_Output[px] = float4(unjitRGB, curSample.a);
        return;
    }

    float3 histTM = SampleTonemappedCatmullRom(g_History, prevUv);

    // Debug 4: Un-clamped live temporal history
    if (g_DebugView == 4u)
    {
        float3 histRGB  = clamp(InvToneMap(histTM), 0.0f, 65504.0f);
        float3 liveHist = SanitizeHDR(lerp(histRGB, curColor, 0.08f));
        g_Output[px] = float4(liveHist, curSample.a);
        return;
    }

    // Rounded 3x3 (Cross + Box) neighborhood + Karis-weighted YCoCg variance clipping
    float3 m1       = 0.0f;
    float3 m2       = 0.0f;
    float  wSum     = 0.0f;
    float3 minBox   = float3( 1e9f,  1e9f,  1e9f);
    float3 maxBox   = float3(-1e9f, -1e9f, -1e9f);
    float3 minCross = float3( 1e9f,  1e9f,  1e9f);
    float3 maxCross = float3(-1e9f, -1e9f, -1e9f);
    float3 curYCoCg = 0.0f;

    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            int2   p = clamp(int2(px) + int2(x, y), int2(0, 0), int2(maxPx));
            float3 s = RGBToYCoCg(ToneMap(g_Color.Load(int3(p, 0)).rgb));
            if (x == 0 && y == 0)
                curYCoCg = s;

            float kw = 1.0f / (1.0f + max(s.x, 0.0f));
            m1   += s * kw;
            m2   += (s * s) * kw;
            wSum += kw;

            minBox = min(minBox, s);
            maxBox = max(maxBox, s);
            if (abs(x) + abs(y) <= 1)
            {
                minCross = min(minCross, s);
                maxCross = max(maxCross, s);
            }
        }
    }

    float  invW     = 1.0f / max(wSum, 1e-5f);
    float3 mean     = m1 * invW;
    float3 stddev   = sqrt(max(m2 * invW - mean * mean, 0.0f));
    float3 minRound = 0.5f * (minBox + minCross);
    float3 maxRound = 0.5f * (maxBox + maxCross);

    float speed     = length(mvPx);
    float antiGhost = saturate(g_AntiGhost);
    float stillness = saturate(1.0f - speed * 4.0f) * (1.0f - disocc) * (1.0f - reactive);

    float staticGam = lerp(1.45f, 0.85f, antiGhost);
    float motionGam = lerp(0.85f, 0.55f, antiGhost);
    float tightT    = saturate(speed * 0.045f + reactive * 0.55f + disocc * 0.85f);
    float gamma     = lerp(staticGam, motionGam, tightT);
    // On genuinely stationary pixels, relax variance clipping toward the full 3x3 box so
    // frame-to-frame Halton jitter in the 3x3 neighborhood cannot slice converged 1-px detail.
    gamma          += stillness * (0.45f + 0.45f * saturate(g_AntiFlicker));

    float3 clampMin = lerp(minRound, minBox, stillness);
    float3 clampMax = lerp(maxRound, maxBox, stillness);
    float3 aabbMin  = max(clampMin, mean - gamma * stddev);
    float3 aabbMax  = min(clampMax, mean + gamma * stddev);

    float3 rawHistYCoCg = RGBToYCoCg(histTM);
    float3 histYCoCg    = ClipAABB(aabbMin, aabbMax, curYCoCg, rawHistYCoCg);
    // Drop calm-stillness damping immediately if history was clipped (e.g. sudden lighting/headlight change)
    float  clipDist     = length(rawHistYCoCg - histYCoCg);
    float  calmStill    = stillness * saturate(1.0f - clipDist * 12.0f);

    float baseAlpha   = clamp(1.0f - g_Strength, 0.03f, 0.50f);
    float flickerMask = (1.0f - disocc) * (1.0f - reactive);
    float lumaDiff    = abs(curYCoCg.x - histYCoCg.x) / max(max(curYCoCg.x, histYCoCg.x), 0.15f);
    float flickerMul  = lerp(1.0f, 1.0f - 0.55f * saturate(lumaDiff * 1.5f), saturate(g_AntiFlicker) * flickerMask);

    // Gaussian sub-pixel sample weight centered on (px + 0.5) + steady-state convergence over
    // multiple 16-phase Halton cycles eliminates ±0.5 px jitter bleed on static textured surfaces
    // while keeping motion/disocclusion responsiveness 100% unchanged (calmStill == 0 in motion).
    float jitDist2    = dot(g_JitterPx, g_JitterPx);
    float jitWeight   = exp(-2.4f * jitDist2);
    float stillMul    = lerp(1.0f, lerp(0.45f, 0.22f, saturate(g_AntiFlicker)) * jitWeight, calmStill);

    float speedBoost  = saturate(speed * 0.015f) * lerp(0.08f, 0.22f, antiGhost);
    float disoccAlpha = disocc * lerp(0.60f, 0.92f, antiGhost);
    float reactAlpha  = reactive * 0.68f;
    float alpha       = saturate(max(baseAlpha * flickerMul * stillMul + speedBoost, max(disoccAlpha, reactAlpha)));

    float3 curFinalYCoCg = curYCoCg;
    if (alpha > 0.15f)
    {
        float  unjitT  = saturate((alpha - 0.15f) * 2.2f);
        float3 unjitTM = SampleTonemappedCatmullRom(g_Color, uv + g_JitterPx * g_InvRenderSize);
        curFinalYCoCg  = lerp(curYCoCg, RGBToYCoCg(unjitTM), unjitT);
    }

    float3 blendedYCoCg = lerp(histYCoCg, curFinalYCoCg, alpha);
    float3 finalRGB     = clamp(InvToneMap(YCoCgToRGB(blendedYCoCg)), 0.0f, 65504.0f);

    g_Output[px] = float4(finalRGB, curSample.a);
}
