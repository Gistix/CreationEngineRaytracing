// Projects the upper half of the sky cube into the disc sampled on ray misses.
#include "GameColor.hlsli"

TextureCube<float4> CubeMap : register(t0);
SamplerState LinearSampler : register(s0);
RWTexture2D<float4> Hemisphere : register(u0);

[numthreads(8, 8, 1)]
void main(uint2 id : SV_DispatchThreadID)
{
    uint width, height;
    Hemisphere.GetDimensions(width, height);

    const float2 xy = (float2(id) + 0.5) / float2(width, height) * 2.0 - 1.0;
    const float r = length(xy);
    const float phi = atan2(xy.y, xy.x);
    const float z = 1.0 - r * r;
    const float k = sqrt(saturate(1.0 - z * z));

    const float3 color = CubeMap.SampleLevel(LinearSampler, float3(k * cos(phi), k * sin(phi), z), 0.0).rgb;
    Hemisphere[id] = float4(GameToLinear(color), 1.0);
}
