// downsample_copy.hlsl - Fast bilinear display-to-scene downsample (SM 5.0)
// Writes an anti-aliased, dejittered copy of the upscaled output back into GTA V's
// scene_tex (render_w x render_h) so bloom, eye-adaptation, DOF, and fallback paths
// never see raw jittered pixels when Frame Scaling < 1.0.

cbuffer DownsampleParams : register(b0)
{
    uint2  g_DstSize;
    float2 g_InvDstSize;
};

Texture2D<float4>   g_Src    : register(t0);
SamplerState        g_Linear : register(s0);
RWTexture2D<float4> g_Dst    : register(u0);

float3 SanitizeHDR(float3 c)
{
    uint3 bits = asuint(c);
    bool3 ok = (bits & 0x7F800000u) != 0x7F800000u;
    return float3(
        ok.r ? clamp(c.r, 0.0f, 65504.0f) : 0.0f,
        ok.g ? clamp(c.g, 0.0f, 65504.0f) : 0.0f,
        ok.b ? clamp(c.b, 0.0f, 65504.0f) : 0.0f);
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= g_DstSize.x || dtid.y >= g_DstSize.y)
        return;

    float2 uv = (float2(dtid.xy) + 0.5f) * g_InvDstSize;
    float4 s = g_Src.SampleLevel(g_Linear, uv, 0);
    g_Dst[dtid.xy] = float4(SanitizeHDR(s.rgb), s.a);
}
