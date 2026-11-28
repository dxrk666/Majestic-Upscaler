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

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= g_DstSize.x || dtid.y >= g_DstSize.y)
        return;

    float2 uv = (float2(dtid.xy) + 0.5f) * g_InvDstSize;
    g_Dst[dtid.xy] = g_Src.SampleLevel(g_Linear, uv, 0);
}
