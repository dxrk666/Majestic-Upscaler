// motion_vectors.hlsl - Shared Camera + Per-Object 3D Vehicle/Ped Motion Vectors,
// Reactive Mask, Depth Copy, and Geometric Depth Disocclusion Compute Shader (SM 5.0)
// GTA V Legacy uses reversed-Z depth (near = 1.0, far = 0.0).
// Outputs:
//   u0 (R16G16_FLOAT): pixel-space motion vectors (prev_pixel - cur_pixel)
//   u1 (R8_UNORM):     optional reactive mask (rain/glass/headlights/neon) — shared directly with FSR 3.1 & TAA
//   u2 (R32_FLOAT):    optional fused depth copy (FSR 3.1 D3D12 interop OR TAA prev-depth archive)
//   u3 (R8_UNORM):     optional geometric depth disocclusion mask (TAA & Disocclusion debug)

struct MovingObject
{
    row_major float4x4 curRelToPrevClip; // T(camPosCur) * inv(WorldCur) * WorldPrev * PrevVP
    float4 centerRel_radiusSq;           // xyz = objCenter - camPosCur, w = bounding radius^2
    float4 axisX_extX;                   // xyz = local right axis, w = half-extent X
    float4 axisY_extY;                   // xyz = local forward axis, w = half-extent Y
    float4 axisZ_extZ;                   // xyz = local up axis, w = half-extent Z
    float4 screenUvBounds;               // xy = minUV, zw = maxUV (conservative 2D screen AABB)
};

cbuffer MotionParams : register(b0)
{
    row_major float4x4 g_CurClipToPrevClip;    // double-precision CurInvVP * PrevVP (unjittered)
    row_major float4x4 g_CurClipToCamRelWorld; // double-precision CurInvVP * T(-camPosCur)
    float2 g_RenderSize;
    float2 g_InvRenderSize;
    float2 g_JitterPx;
    float2 g_PrevJitterPx;
    float4 g_ObjectsUvBounds;                  // union 2D screen AABB of all moving objects
    uint   g_Reset;
    uint   g_ObjectCount;
    uint   g_ReactiveEnabled;                  // bit 0 = reactive enabled, bit 1 = g_GameExposure (t4) bound
    uint   g_HasPreGlassDepth;
    uint   g_CopyDepth;
    uint   g_DisoccEnabled;                    // 1 = write geometric depth disocclusion to u3
    uint   g_HasPrevDepth;                     // 1 = g_PrevDepth (t3) is valid
    float  g_DisoccSensitivity;                // [0.0 .. 1.0]
};

cbuffer MovingObjectsCB : register(b1)
{
    MovingObject g_Objects[32];
};

Texture2D<float>    g_Depth          : register(t0); // Pre-glass opaque depth (or scene depth)
Texture2D<float>    g_PostAlphaDepth : register(t1); // Post-alpha scene depth
Texture2D<float4>   g_SceneColor     : register(t2); // Current HDR scene color
Texture2D<float>    g_PrevDepth      : register(t3); // Previous frame opaque depth (R32_FLOAT, TAA only)
Texture2D<float4>   g_GameExposure   : register(t4); // Optional GTA V VS t1 (1x1 RGBA32F: .r = linear exposure)

RWTexture2D<float2> g_OutMV          : register(u0);
RWTexture2D<float>  g_OutReactive    : register(u1);
RWTexture2D<float>  g_OutDepthCopy   : register(u2);
RWTexture2D<float>  g_OutDisocc      : register(u3);

float CalcLuma(float3 c)
{
    uint3 bits = asuint(c);
    bool3 ok   = (bits & 0x7F800000u) != 0x7F800000u;
    float3 s   = float3(
        ok.r ? clamp(c.r, 0.0f, 65504.0f) : 0.0f,
        ok.g ? clamp(c.g, 0.0f, 65504.0f) : 0.0f,
        ok.b ? clamp(c.b, 0.0f, 65504.0f) : 0.0f);
    return dot(s, float3(0.2126f, 0.7152f, 0.0722f));
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    uint2 px  = dtid.xy;
    uint2 dim = uint2(g_RenderSize);
    if (px.x >= dim.x || px.y >= dim.y)
        return;
    uint2 maxPx = dim - 1;

    float depth = g_Depth.Load(int3(px, 0));

    if (g_CopyDepth != 0u)
    {
        g_OutDepthCopy[px] = depth;
    }

    // --- 1. Exposure-Normalized Reactive Mask (translucent glass, rain streaks, headlights, neon) ---
    if ((g_ReactiveEnabled & 1u) != 0u)
    {
        float reactive = 0.0f;

        if (g_HasPreGlassDepth != 0u)
        {
            float postDepth = g_PostAlphaDepth.Load(int3(px, 0));
            // Reversed-Z: genuine translucent glass/rain in front of opaque background has postDepth > depth
            // with meaningful separation (filters out coplanar concrete/road decals and alpha-edge depth noise).
            float dGap = postDepth - depth;
            if (dGap > max(2e-4f, depth * 0.05f))
            {
                reactive = max(reactive, 0.35f);
            }
        }

        // Normalize linear HDR luminance by GTA V's live exposure (VS t1.r) so sunlit daytime concrete,
        // sand, grass, and walls never falsely trigger reactivity while genuine headlights/neon/sparks still do.
        float expScale = 1.0f;
        if ((g_ReactiveEnabled & 2u) != 0u)
        {
            float4 ge = g_GameExposure.Load(int3(0, 0, 0));
            uint rBits = asuint(ge.r);
            if ((rBits & 0x7F800000u) != 0x7F800000u && ge.r > 0.05f && ge.r < 64.0f)
            {
                expScale = ge.r;
            }
        }

        float3 colC = max(g_SceneColor.Load(int3(px, 0)).rgb, 0.0f);
        float  lumC = CalcLuma(colC) * expScale;
        if (lumC > 10.0f)
        {
            reactive = max(reactive, saturate((lumC - 10.0f) * 0.05f) * 0.35f);
        }

        float lumL = CalcLuma(g_SceneColor.Load(int3(clamp(int2(px) + int2(-1,  0), int2(0, 0), int2(maxPx)), 0)).rgb) * expScale;
        float lumR = CalcLuma(g_SceneColor.Load(int3(clamp(int2(px) + int2( 1,  0), int2(0, 0), int2(maxPx)), 0)).rgb) * expScale;
        float lumU = CalcLuma(g_SceneColor.Load(int3(clamp(int2(px) + int2( 0, -1), int2(0, 0), int2(maxPx)), 0)).rgb) * expScale;
        float lumD = CalcLuma(g_SceneColor.Load(int3(clamp(int2(px) + int2( 0,  1), int2(0, 0), int2(maxPx)), 0)).rgb) * expScale;
        float avgN = 0.25f * (lumL + lumR + lumU + lumD);
        float spike = max(0.0f, lumC - avgN * 2.5f);
        if (spike > 3.5f)
        {
            reactive = max(reactive, saturate((spike - 3.5f) * 0.15f) * 0.35f);
        }

        g_OutReactive[px] = saturate(reactive);
    }

    // --- 2. Camera + Per-Object 3D Vehicle/Ped Motion Vectors ---
    if (g_Reset != 0u)
    {
        g_OutMV[px] = float2(0.0f, 0.0f);
        if (g_DisoccEnabled != 0u)
            g_OutDisocc[px] = 1.0f;
        return;
    }

    float2 curUv     = (float2(px) + 0.5f - g_JitterPx) * g_InvRenderSize;
    float2 curNdc    = float2(curUv.x * 2.0f - 1.0f, 1.0f - curUv.y * 2.0f);
    float  safeDepth = max(depth, 1e-6f);

    float4 prevClip = mul(float4(curNdc, safeDepth, 1.0f), g_CurClipToPrevClip);

    if (g_ObjectCount > 0u && depth > 1e-3f &&
        curUv.x >= g_ObjectsUvBounds.x && curUv.x <= g_ObjectsUvBounds.z &&
        curUv.y >= g_ObjectsUvBounds.y && curUv.y <= g_ObjectsUvBounds.w)
    {
        bool   relReady = false;
        float3 relPos   = float3(0.0f, 0.0f, 0.0f);
        uint   count    = min(g_ObjectCount, 32u);
        [loop]
        for (uint i = 0; i < count; ++i)
        {
            float4 uvB = g_Objects[i].screenUvBounds;
            if (curUv.x < uvB.x || curUv.x > uvB.z || curUv.y < uvB.y || curUv.y > uvB.w)
                continue;

            if (!relReady)
            {
                float4 relW4 = mul(float4(curNdc, safeDepth, 1.0f), g_CurClipToCamRelWorld);
                if (!(abs(relW4.w) > 1e-6f))
                    break;
                relPos   = relW4.xyz / relW4.w;
                relReady = true;
            }

            float3 d = relPos - g_Objects[i].centerRel_radiusSq.xyz;
            if (!(dot(d, d) <= g_Objects[i].centerRel_radiusSq.w))
                continue;

            float lx = dot(d, g_Objects[i].axisX_extX.xyz);
            if (!(abs(lx) <= g_Objects[i].axisX_extX.w)) continue;
            float ly = dot(d, g_Objects[i].axisY_extY.xyz);
            if (!(abs(ly) <= g_Objects[i].axisY_extY.w)) continue;
            float lz = dot(d, g_Objects[i].axisZ_extZ.xyz);
            if (!(abs(lz) <= g_Objects[i].axisZ_extZ.w)) continue;

            prevClip = mul(float4(relPos, 1.0f), g_Objects[i].curRelToPrevClip);
            break;
        }
    }

    if (!(prevClip.w > 1e-4f))
    {
        g_OutMV[px] = float2(0.0f, 0.0f);
        if (g_DisoccEnabled != 0u)
            g_OutDisocc[px] = 1.0f;
        return;
    }

    float  invPrevW = 1.0f / prevClip.w;
    float2 prevNdc  = prevClip.xy * invPrevW;
    float2 prevUv   = float2(prevNdc.x * 0.5f + 0.5f, 0.5f - prevNdc.y * 0.5f);
    float2 mvPx     = (prevUv - curUv) * g_RenderSize;

    uint2 mvBits = asuint(mvPx);
    if ((mvBits.x & 0x7F800000u) == 0x7F800000u || (mvBits.y & 0x7F800000u) == 0x7F800000u)
        mvPx = float2(0.0f, 0.0f);
    else
        mvPx = clamp(mvPx, -16384.0f, 16384.0f);

    g_OutMV[px] = mvPx;

    // --- 3. Subpixel-Accurate Geometric Depth Disocclusion (TAA & Disocclusion Debug only) ---
    if (g_DisoccEnabled != 0u)
    {
        float disocc = 0.0f;
        if (any(prevUv < 0.0f) || any(prevUv > 1.0f))
        {
            disocc = 1.0f;
        }
        else if (g_HasPrevDepth != 0u)
        {
            float  expectedPrevDepth = saturate(prevClip.z * invPrevW);
            float2 prevDepthPxF      = prevUv * g_RenderSize + g_PrevJitterPx - 0.5f;
            int2   p0                = clamp(int2(floor(prevDepthPxF)), int2(0, 0), int2(maxPx));
            int2   p1                = min(p0 + int2(1, 1), int2(maxPx));

            float pd00  = g_PrevDepth.Load(int3(p0.x, p0.y, 0));
            float pd10  = g_PrevDepth.Load(int3(p1.x, p0.y, 0));
            float pd01  = g_PrevDepth.Load(int3(p0.x, p1.y, 0));
            float pd11  = g_PrevDepth.Load(int3(p1.x, p1.y, 0));
            float pdMin = min(min(pd00, pd10), min(pd01, pd11));
            float pdMax = max(max(pd00, pd10), max(pd01, pd11));

            bool curSky  = (depth <= 1.5e-5f);
            bool prevSky = (pdMax <= 1.5e-5f);
            if (curSky && (pdMin <= 1.5e-5f))
            {
                disocc = 0.0f;
            }
            else if (curSky != prevSky)
            {
                disocc = 1.0f;
            }
            else
            {
                float depthGap = max(0.0f, max(pdMin - expectedPrevDepth, expectedPrevDepth - pdMax));
                float refDepth = max(expectedPrevDepth, max(pdMax, 1.5e-5f));
                float relErr   = depthGap / refDepth;
                float thresh   = lerp(0.095f, 0.032f, saturate(g_DisoccSensitivity));
                disocc = saturate((relErr - thresh) / 0.09f);
            }
        }
        g_OutDisocc[px] = disocc;
    }
}
