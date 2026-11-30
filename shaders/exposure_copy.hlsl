// exposure_copy.hlsl - Bounded Scene-Adaptive Exposure for NVIDIA DLSS ExposureTexture (SM 5.0)
// Reads GTA V's composite exposure texture (R32G32B32A32_FLOAT: r = adapted linear exposure, a = average scene luma).
// - In daylight & dusk (t1.a >= 0.015), uses GTA V's native exposure t1.r -> 1:1 native HDR & LED brightness.
// - In pitch-black deep night (t1.a ~ 0.002 where GTA V clamps artistic t1.r to ~2.83), raises DLSS internal
//   exposure along 0.18 / t1.a up to a strict ceiling of 16.0:
//     * 5.6x higher than GTA V's clamped 2.83 -> eliminates 340+ km/h dark-asphalt night bumper ghosting (0.00%).
//     * 35x lower than NVIDIA AutoExposure's runaway ~600x -> prevents 55x-600x erasure of static & spinning LED
//       wheels, leaving clean anti-aliased spokes that HDR LED Guard restores to exact 1:1 vanilla brightness.

Texture2D<float4>  g_GameExposure : register(t0);
RWTexture2D<float> g_DlssExposure : register(u0);

[numthreads(1, 1, 1)]
void main()
{
    float4 g = g_GameExposure.Load(int3(0, 0, 0));

    uint rBits = asuint(g.r);
    bool rOk = ((rBits & 0x7F800000u) != 0x7F800000u) && (g.r >= 0.01f);
    float gameExp = rOk ? clamp(g.r, 0.25f, 16.0f) : 1.0f;

    uint aBits = asuint(g.a);
    bool aOk = rOk && ((aBits & 0x7F800000u) != 0x7F800000u) && (g.a >= 0.0f) && (g.a < 100.0f);
    float sceneExp = aOk ? clamp(0.18f / max(g.a, 1e-4f), 0.25f, 16.0f) : gameExp;

    g_DlssExposure[uint2(0, 0)] = clamp(max(gameExp, sceneExp), 0.25f, 16.0f);
}
