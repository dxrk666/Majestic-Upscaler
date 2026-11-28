// depth_copy.hlsl - Copies reversed-Z depth SRV (any format: D32S8/D24S8/D32F) into an R32_FLOAT UAV
cbuffer CopyParams : register(b0)
{
    uint2 g_Size;
    uint2 _pad0;
};

Texture2D<float>   g_DepthIn  : register(t0);
RWTexture2D<float> g_DepthOut : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= g_Size.x || dtid.y >= g_Size.y)
        return;
    g_DepthOut[dtid.xy] = g_DepthIn.Load(int3(dtid.xy, 0));
}
