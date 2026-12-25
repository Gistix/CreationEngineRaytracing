// Replaces the raster scene with the upscaled one, which already holds the sky. Alpha stays the game's.
#include "GameColor.hlsli"

Texture2D<float4> Upscaled : register(t0);
Texture2D<float4> Scene : register(t1);
RWTexture2D<float4> Output : register(u0);

[numthreads(8, 8, 1)]
void main(uint2 id : SV_DispatchThreadID)
{
    uint width, height;
    Output.GetDimensions(width, height);
    if (id.x >= width || id.y >= height)
        return;

    Output[id] = float4(LinearToGame(Upscaled[id].rgb), Scene[id].a);
}
