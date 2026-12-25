// Replaces the raster scene with the path traced one wherever a primary ray hit (Traced.a is 1).
// The game's deferred composite already fogged the raster scene, so the traced color gets the same fog.
#include "Fog.hlsli"
#include "GameColor.hlsli"
#include "IsFinite.hlsli"
#include "SceneConstants.hlsli"

Texture2D<float4> Traced : register(t0);
Texture2D<float4> Scene : register(t1);
Texture2D<float> TracedDepth : register(t2);
RWTexture2D<float4> Output : register(u0);

[numthreads(8, 8, 1)]
void main(uint2 id : SV_DispatchThreadID)
{
    uint width, height;
    Output.GetDimensions(width, height);
    if (id.x >= width || id.y >= height)
        return;

    // The game's lighting shaders decode the normals of an empty G-buffer to NaN, which culling leaves almost everywhere.
    // Blending would keep it even where traced.a is 1.
    float4 scene = Scene[id];
    if (!IsFinite(scene.rgb))
        scene.rgb = 0.0;

    if (any(id >= OutputExtent)) {
        Output[id] = scene;
        return;
    }

    const uint2 tracedPixel = ToTracedPixel(float2(id) + 0.5);
    const float4 traced = Traced[tracedPixel];
    const float depth = TracedDepth[tracedPixel];
    float3 color = traced.rgb;

    if (FogEnabled && traced.a > 0.0 && depth < 1.0)
        color = ApplyFogAt(color, (float2(id) + 0.5) / float2(OutputExtent), depth);

    Output[id] = float4(lerp(scene.rgb, LinearToGame(color), saturate(traced.a)), scene.a);
}
