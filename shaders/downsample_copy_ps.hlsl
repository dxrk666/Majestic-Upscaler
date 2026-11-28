// downsample_copy_ps.hlsl - Direct-to-RTV bilinear display-to-scene downsample (SM 5.0)
// Eliminates intermediate down_tex allocation and CopyResource when Frame Scaling < 1.0.

Texture2D<float4> g_Src    : register(t0);
SamplerState      g_Linear : register(s0);

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    return g_Src.SampleLevel(g_Linear, uv, 0);
}
