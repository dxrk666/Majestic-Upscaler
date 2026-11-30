// downsample_copy_ps.hlsl - Direct-to-RTV bilinear display-to-scene downsample (SM 5.0)
// Eliminates intermediate down_tex allocation and CopyResource when Frame Scaling < 1.0.

Texture2D<float4> g_Src    : register(t0);
SamplerState      g_Linear : register(s0);

float3 SanitizeHDR(float3 c)
{
    uint3 bits = asuint(c);
    bool3 ok = (bits & 0x7F800000u) != 0x7F800000u;
    return float3(
        ok.r ? clamp(c.r, 0.0f, 65504.0f) : 0.0f,
        ok.g ? clamp(c.g, 0.0f, 65504.0f) : 0.0f,
        ok.b ? clamp(c.b, 0.0f, 65504.0f) : 0.0f);
}

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    float4 s = g_Src.SampleLevel(g_Linear, uv, 0);
    return float4(SanitizeHDR(s.rgb), s.a);
}
