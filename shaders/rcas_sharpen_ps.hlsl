// rcas_sharpen_ps.hlsl - Direct-to-RTV HDR-Aware Robust Contrast Adaptive Sharpening Pixel Shader (SM 5.0)
// Eliminates intermediate sharp_tex allocation and full-frame CopyResource when delivering at native 1:1.

cbuffer SharpenParams : register(b0)
{
    uint2  g_Size;
    float  g_Sharpness; // [0.0 .. 1.0]
    float  g_HdrRestore;
    uint2  g_RenderSize;
    float2 g_JitterPx;
    uint   g_HasExposure;
    float3 g_Pad;
};

Texture2D<float4> g_Input : register(t0);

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

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    int2 maxP = max(int2(g_Size) - 1, int2(0, 0));
    int2 px   = clamp(int2(pos.xy), int2(0, 0), maxP);

    float4 center = g_Input.Load(int3(px, 0));
    float3 e = SanitizeHDR(center.rgb);
    if (g_Sharpness <= 0.001f)
        return float4(e, center.a);

    float3 b = SanitizeHDR(g_Input.Load(int3(clamp(px + int2( 0, -1), int2(0, 0), maxP), 0)).rgb);
    float3 d = SanitizeHDR(g_Input.Load(int3(clamp(px + int2(-1,  0), int2(0, 0), maxP), 0)).rgb);
    float3 f = SanitizeHDR(g_Input.Load(int3(clamp(px + int2( 1,  0), int2(0, 0), maxP), 0)).rgb);
    float3 h = SanitizeHDR(g_Input.Load(int3(clamp(px + int2( 0,  1), int2(0, 0), maxP), 0)).rgb);

    float3 bt = ToneMapRGB(b);
    float3 dt = ToneMapRGB(d);
    float3 et = ToneMapRGB(e);
    float3 ft = ToneMapRGB(f);
    float3 ht = ToneMapRGB(h);

    float3 mn4 = min(min(bt, dt), min(ft, ht));
    float3 mx4 = max(max(bt, dt), max(ft, ht));

    float3 mn = min(mn4, et);
    float3 mx = max(mx4, et);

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

    float3 resT   = clamp((w * (bt + dt + ft + ht) + et) / (4.0f * w + 1.0f), 0.0f, 0.9999f);
    float3 result = clamp(InvToneMapRGB(resT), 0.0f, 65504.0f);

    return float4(result, center.a);
}
