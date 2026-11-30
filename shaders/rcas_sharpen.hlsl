// rcas_sharpen.hlsl - HDR-Aware Robust Contrast Adaptive Sharpening + Fused Night-Only HDR LED Guard (SM 5.0)
// Applied as the final post-upscaler pass for Built-in TAA, DLSS, and FSR 3.1.
// When g_HdrRestore > 0 (DLSS with HDR LED Guard enabled), restores linear HDR energy
// lost on thin 1-2px high-contrast night emissives (LED wheel spokes, thin neon, tiny streetlights)
// while auto-disabling in daylight (via g_GameExposure.a) and leaving ordinary textures 100% untouched
// (zero daytime texture vibration, zero night ghosting, zero halos, zero firefly shimmer).

cbuffer SharpenParams : register(b0)
{
    uint2  g_Size;        // Output (display) resolution
    float  g_Sharpness;   // [0.0 .. 1.0]
    float  g_HdrRestore;  // [0.0 .. 1.0] (1.0 for DLSS + HDR LED Guard, 0.0 otherwise)
    uint2  g_RenderSize;  // Input (render) resolution (may be < g_Size when Frame Scaling < 1.0)
    uint   g_HasExposure; // 1 if g_GameExposure (t2) is bound
    float  g_Pad;
};

Texture2D<float4>   g_Input        : register(t0); // Upscaled/AA color (g_Size)
Texture2D<float4>   g_OrigColor    : register(t1); // Pre-upscaler GTA V HDR color (g_RenderSize), optional
Texture2D<float4>   g_GameExposure : register(t2); // GTA V composite VS t1 exposure texture, optional
SamplerState        g_LinearClamp  : register(s0);
RWTexture2D<float4> g_Output       : register(u0);

float3 SanitizeHDR(float3 c)
{
    uint3 bits = asuint(c);
    bool3 ok = (bits & 0x7F800000u) != 0x7F800000u;
    return float3(
        ok.r ? clamp(c.r, 0.0f, 65504.0f) : 0.0f,
        ok.g ? clamp(c.g, 0.0f, 65504.0f) : 0.0f,
        ok.b ? clamp(c.b, 0.0f, 65504.0f) : 0.0f);
}

float3 ToneMapRGB(float3 c)
{
    float m = max(c.r, max(c.g, c.b));
    return c / (1.0f + m);
}

float3 InvToneMapRGB(float3 c)
{
    float m = max(c.r, max(c.g, c.b));
    return c / max(1.0f - m, 1e-4f);
}

float Luma(float3 c)
{
    return dot(c, float3(0.2126f, 0.7152f, 0.0722f));
}

float3 RestoreThinHdrEmissive(
    int2 px, float3 colOut,
    bool hasCross, float crossB, float crossD, float crossF, float crossH,
    out float appliedGain)
{
    appliedGain = 1.0f;
    if (g_HasExposure == 0u)
        return colOut;

    float expScale    = 2.5f;
    float nightWeight = 0.0f;
    {
        float4 g = g_GameExposure.Load(int3(0, 0, 0));
        uint rBits = asuint(g.r);
        bool rOk   = ((rBits & 0x7F800000u) != 0x7F800000u) && (g.r >= 0.01f);
        if (rOk)
            expScale = clamp(g.r, 0.25f, 16.0f);

        uint aBits = asuint(g.a);
        if (rOk && ((aBits & 0x7F800000u) != 0x7F800000u) && g.a >= 0.0f && g.a < 100.0f)
        {
            // Auto-disable in daylight, overcast, shade, and bright sunset (scene luma >= 0.035):
            // AdaptiveExp stays near native GTA V exposure so DLSS preserves LEDs natively and
            // all textures stay bit-exact (0.000% modification, zero vibration).
            // Smoothly ramps in across late dusk (0.035 -> 0.012) and runs at 1.0 in deep night & tunnels (g.a >= 0).
            nightWeight = 1.0f - smoothstep(0.012f, 0.035f, g.a);
        }
    }

    if (nightWeight <= 0.001f)
        return colOut;

    float curL = Luma(colOut);
    // Fast exposure-normalized early-out: pitch-black night road/shadows are NEVER touched,
    // while deep-night LED spokes crushed 10x-25x by AutoExposure still pass cleanly.
    if (curL * expScale < 0.008f)
        return colOut;

    int2   maxInP    = max(int2(g_RenderSize) - 1, int2(0, 0));
    int2   maxOutP   = max(int2(g_Size) - 1, int2(0, 0));
    float2 fOutSize  = max(float2(g_Size), float2(1.0f, 1.0f));
    float2 fInSize   = max(float2(g_RenderSize), float2(1.0f, 1.0f));
    float2 scaleToIn = fInSize / fOutSize;
    float2 outPerIn  = fOutSize / fInSize;
    float2 invOutSz  = 1.0f / fOutSize;
    bool   is1to1    = (g_Size.x == g_RenderSize.x && g_Size.y == g_RenderSize.y);

    // Anchor 3x3 input window without jitter-offset hopping so neighborhood bounds stay frame-stable
    int2   inC       = is1to1 ? clamp(px, int2(0, 0), maxInP)
                              : clamp(int2(floor((float2(px) + 0.5f) * scaleToIn)), int2(0, 0), maxInP);
    float2 outCenter = float2(px) + 0.5f;

    float sumIn = 0.0f, maxIn = 0.0f, secMaxIn = 0.0f, minIn = 1e9f;
    float sumOut = 0.0f, maxOut = 0.0f, minOut = 1e9f;

    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            // Point .Load() on pre-DLSS input avoids bilinear dilution of 1px LED spokes
            int2 ip = clamp(inC + int2(dx, dy), int2(0, 0), maxInP);
            float Li = Luma(SanitizeHDR(g_OrigColor.Load(int3(ip, 0)).rgb));
            sumIn += Li;
            if (Li > maxIn)
            {
                secMaxIn = maxIn;
                maxIn    = Li;
            }
            else if (Li > secMaxIn)
            {
                secMaxIn = Li;
            }
            minIn = min(minIn, Li);

            float Lo;
            if (is1to1)
            {
                if (dx == 0 && dy == 0)
                    Lo = curL;
                else if (hasCross && dx == 0 && dy == -1)
                    Lo = crossB;
                else if (hasCross && dx == -1 && dy == 0)
                    Lo = crossD;
                else if (hasCross && dx == 1 && dy == 0)
                    Lo = crossF;
                else if (hasCross && dx == 0 && dy == 1)
                    Lo = crossH;
                else
                    Lo = Luma(SanitizeHDR(g_Input.Load(int3(clamp(px + int2(dx, dy), int2(0, 0), maxOutP), 0)).rgb));
            }
            else
            {
                // Exact render-pixel-matched footprint on post-DLSS output for Frame Scaling < 1.0
                float2 outUv = (outCenter + float2(dx, dy) * outPerIn) * invOutSz;
                Lo = Luma(SanitizeHDR(g_Input.SampleLevel(g_LinearClamp, outUv, 0).rgb));
            }
            sumOut += Lo;
            maxOut = max(maxOut, Lo);
            minOut = min(minOut, Lo);
        }
    }

    float exMaxIn  = max(maxIn  - minIn,  0.0f);
    float exMaxOut = max(maxOut - minOut, 0.0f);
    float exSumIn  = max(sumIn  - 9.0f * minIn,  0.0f);
    float exSumOut = max(sumOut - 9.0f * minOut, 0.0f);

    // Only intervene on bright high-contrast emissives genuinely suppressed by >35%
    if (maxIn * expScale < 0.40f || exSumIn <= exSumOut * 1.35f)
        return colOut;

    // Anti-firefly continuity guard: continuous 1px LED spokes have >=2 bright pixels in 3x3 (cont ~ 1.0),
    // while isolated single-frame specular aliasing glints have secMaxIn ~ minIn (cont ~ 0.0) and stay suppressed.
    float cont       = saturate((secMaxIn - minIn) / max(exMaxIn * 0.25f, 1e-5f));
    float effMaxIn   = minIn + exMaxIn * (0.20f + 0.80f * cont);
    float effExSumIn = max(exSumIn - (maxIn - effMaxIn), 0.0f);
    if (effExSumIn <= exSumOut * 1.35f)
        return colOut;

    float visGate       = smoothstep(0.35f, 0.80f, exMaxIn * expScale);
    float contrastRatio = maxIn / max(minIn, 0.002f / expScale);
    float emissiveGate  = smoothstep(10.0f, 24.0f, contrastRatio);
    if (visGate <= 0.001f || emissiveGate <= 0.001f)
        return colOut;

    // Scale-invariant relative prominence on DLSS anti-aliased shape (zero hardcoded linear offsets, zero halos)
    float relPos   = saturate((curL - minOut) / max(exMaxOut, 1e-5f));
    float featureW = smoothstep(0.06f, 0.26f, relPos);
    if (featureW <= 0.001f)
        return colOut;

    float energyGain   = effExSumIn / max(exSumOut, 1e-5f);
    float suppressGate = smoothstep(1.35f, 1.85f, energyGain);
    if (suppressGate <= 0.001f)
        return colOut;

    float peakGain     = max(effMaxIn - minIn, 0.0f) / max(exMaxOut, 1e-5f);

    // High-contrast thin emissives only (LED wheel spokes, neon, streetlights):
    // C1-smooth excess-energy + core-peak restore (up to 25x) to undo deep-night suppression
    // without touching ordinary sunlit, headlight-lit, or streetlamp-lit textures (zero jitter/vibration).
    float coreBlend    = 0.55f * smoothstep(0.35f, 0.85f, relPos);
    float emissiveWant = lerp(energyGain, peakGain, coreBlend);
    float maxCap       = 2.5f + 22.5f * cont;
    float emissiveGain = clamp(min(emissiveWant, peakGain * 1.05f), 1.0f, maxCap);

    float gain = 1.0f + (emissiveGain - 1.0f) * visGate * emissiveGate * suppressGate * featureW * nightWeight * saturate(g_HdrRestore);
    appliedGain = gain;

    float newL = minOut + (curL - minOut) * gain;
    float mult = newL / max(curL, 1e-5f);
    return clamp(colOut * mult, 0.0f, 65504.0f);
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    uint2 px = dtid.xy;
    if (px.x >= g_Size.x || px.y >= g_Size.y)
        return;

    int2 maxP     = max(int2(g_Size) - 1, int2(0, 0));
    float4 center = g_Input.Load(int3(px, 0));
    float3 origOut = SanitizeHDR(center.rgb);
    float3 rcasDelta = float3(0.0f, 0.0f, 0.0f);

    bool  hasCross = false;
    float crossB = 0.0f, crossD = 0.0f, crossF = 0.0f, crossH = 0.0f;

    if (g_Sharpness > 0.001f)
    {
        float3 b = SanitizeHDR(g_Input.Load(int3(clamp(int2(px) + int2( 0, -1), int2(0, 0), maxP), 0)).rgb);
        float3 d = SanitizeHDR(g_Input.Load(int3(clamp(int2(px) + int2(-1,  0), int2(0, 0), maxP), 0)).rgb);
        float3 f = SanitizeHDR(g_Input.Load(int3(clamp(int2(px) + int2( 1,  0), int2(0, 0), maxP), 0)).rgb);
        float3 h = SanitizeHDR(g_Input.Load(int3(clamp(int2(px) + int2( 0,  1), int2(0, 0), maxP), 0)).rgb);

        hasCross = true;
        crossB = Luma(b);
        crossD = Luma(d);
        crossF = Luma(f);
        crossH = Luma(h);

        float3 bt = ToneMapRGB(b);
        float3 dt = ToneMapRGB(d);
        float3 et = ToneMapRGB(origOut);
        float3 ft = ToneMapRGB(f);
        float3 ht = ToneMapRGB(h);

        float3 mn4 = min(min(bt, dt), min(ft, ht));
        float3 mx4 = max(max(bt, dt), max(ft, ht));
        float3 mn  = min(mn4, et);
        float3 mx  = max(mx4, et);

        float  peak    = lerp(0.0f, -0.18f, saturate(g_Sharpness));
        float3 hitMin  = mn / max(4.0f * mx, 1e-5f);
        float3 hitMax  = (1.0f - mx) / min(4.0f * mn - 4.0f, -1e-5f);
        float3 lobeRGB = max(-hitMin, hitMax);
        float  lobe    = max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b));
        float  w       = clamp(lobe, peak, 0.0f);

        float bL = Luma(bt); float dL = Luma(dt); float eL = Luma(et);
        float fL = Luma(ft); float hL = Luma(ht);
        float mnL = min(min(min(bL, dL), min(fL, hL)), eL);
        float mxL = max(max(max(bL, dL), max(fL, hL)), eL);
        float nz    = 0.25f * (bL + dL + fL + hL) - eL;
        float range = max(mxL - mnL, 1e-4f);
        float noise = 1.0f - 0.5f * saturate(abs(nz) / range);
        w *= noise;

        float3 resT    = clamp((w * (bt + dt + ft + ht) + et) / (4.0f * w + 1.0f), 0.0f, 0.9999f);
        float3 rcasOut = clamp(InvToneMapRGB(resT), 0.0f, 65504.0f);
        rcasDelta      = rcasOut - origOut;
    }

    float3 result = origOut + rcasDelta;
    if (g_HdrRestore > 0.001f)
    {
        float ledGain = 1.0f;
        float3 ledOut = RestoreThinHdrEmissive(int2(px), origOut, hasCross, crossB, crossD, crossF, crossH, ledGain);
        float rcasAtten = 1.0f - saturate((ledGain - 1.0f) * 0.5f);
        result = clamp(ledOut + rcasDelta * rcasAtten, 0.0f, 65504.0f);
    }

    float outAlpha = center.a;
    if (g_HdrRestore > 0.001f && g_Size.x == g_RenderSize.x && g_Size.y == g_RenderSize.y)
    {
        outAlpha = g_OrigColor.Load(int3(px, 0)).a;
    }

    g_Output[px] = float4(result, outAlpha);
}
