// Copies the raster depth targets (D32) into the R32 float textures shared with D3D11.
// The caller writes them back into the engine's depth-stencil targets with a depth-tested SV_Depth pass.

#include "include/Vulkan.hlsli"

struct ResolveConstants
{
    uint2 Offset;
    uint2 Size;
    uint Slice;
};
VK_PUSH_CONSTANT ConstantBuffer<ResolveConstants> PC : register(b0);

Texture2DArray<float>   Src : register(t0);
RWTexture2DArray<float> Dst : register(u0);

[numthreads(8, 8, 1)]
void Main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    if (any(dispatchThreadID.xy >= PC.Size))
        return;

    const uint3 texel = uint3(dispatchThreadID.xy + PC.Offset, PC.Slice);
    Dst[texel] = Src.Load(int4(texel, 0));
}
