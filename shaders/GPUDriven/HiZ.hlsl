// Farthest-depth pyramid for the GPU driven occlusion culling. One dispatch per mip:
// mip 0 reduces the main depth to half resolution, every other mip reduces the previous one.

#include "include/Vulkan.hlsli"

struct HiZConstants
{
    uint2 SrcSize;
    uint2 DstSize;
};
VK_PUSH_CONSTANT ConstantBuffer<HiZConstants> PC : register(b0);

Texture2D<float>   Src : register(t0);
RWTexture2D<float> Dst : register(u0);

float LoadClamped(int2 texel)
{
    return Src.Load(int3(min(texel, int2(PC.SrcSize) - 1), 0));
}

[numthreads(8, 8, 1)]
void Main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint2 texel = dispatchThreadID.xy;
    if (any(texel >= PC.DstSize))
        return;

    const int2 base = int2(texel * 2);

    float depth = max(max(LoadClamped(base), LoadClamped(base + int2(1, 0))),
                      max(LoadClamped(base + int2(0, 1)), LoadClamped(base + int2(1, 1))));

    // Odd source sizes: the last column/row also covers the texel the 2x2 footprint leaves out
    const bool extraX = (PC.SrcSize.x & 1) && texel.x == PC.DstSize.x - 1;
    const bool extraY = (PC.SrcSize.y & 1) && texel.y == PC.DstSize.y - 1;

    if (extraX)
        depth = max(depth, max(LoadClamped(base + int2(2, 0)), LoadClamped(base + int2(2, 1))));
    if (extraY)
        depth = max(depth, max(LoadClamped(base + int2(0, 2)), LoadClamped(base + int2(1, 2))));
    if (extraX && extraY)
        depth = max(depth, LoadClamped(base + int2(2, 2)));

    Dst[texel] = depth;
}
