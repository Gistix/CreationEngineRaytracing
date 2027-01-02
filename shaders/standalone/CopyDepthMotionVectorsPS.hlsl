// Copies path traced depth and motion vectors over the game's.
// Culled raster geometry leaves the game targets holding only what is still rasterized.
#include "SceneConstants.hlsli"

Texture2D<float> TracedDepth : register(t0);
Texture2D<float4> TracedMotionVectors : register(t1);
Texture2D<float4> Traced : register(t2);

struct PSOutput
{
    float4 MotionVectors : SV_Target0; // rg: motion, a: blend against the game's
    float Depth : SV_Depth;
};

PSOutput main(float4 position : SV_Position)
{
    const uint2 pixel = ToTracedPixel(position.xy);

    PSOutput output;
#if defined(FALLOUT4)
    // SV_Depth bypasses the viewport, the world is rendered in [0.01, 1]. Inverse of GameDepthToClipDepth.
    output.Depth = saturate(TracedDepth[pixel]) * 0.99 + 0.01;
#else
    output.Depth = TracedDepth[pixel];
#endif
    // Misses keep the game's motion vectors, the sky is still rasterized
    output.MotionVectors = float4(TracedMotionVectors[pixel].xy, 0.0, Traced[pixel].a);
    return output;
}
