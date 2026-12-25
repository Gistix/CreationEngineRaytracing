// Builds the scene at the traced resolution for DLSS Ray Reconstruction: the fogged path traced image,
// with the game's sky and its motion vectors where primary rays missed.
#include "Fog.hlsli"
#include "GameColor.hlsli"
#include "IsFinite.hlsli"
#include "SceneConstants.hlsli"

Texture2D<float4> Traced : register(t0);
Texture2D<float> TracedDepth : register(t1);
Texture2D<float4> TracedMotionVectors : register(t2);
Texture2D<float4> Scene : register(t3);
Texture2D<float4> SceneMotionVectors : register(t4);
RWTexture2D<float4> Color : register(u0);
RWTexture2D<float2> MotionVectors : register(u1);

[numthreads(8, 8, 1)]
void main(uint2 id : SV_DispatchThreadID)
{
    if (any(id >= TraceExtent))
        return;

    // The game isn't jittered while upscaling
    const float2 uv = (float2(id) + 0.5 + TraceJitter) / float2(TraceExtent);
    const uint2 scenePixel = uint2(clamp(int2(uv * float2(OutputExtent)), 0, int2(OutputExtent) - 1));

    float3 scene = Scene[scenePixel].rgb;
    if (!IsFinite(scene))
        scene = 0.0;
    scene = GameToLinear(scene);

    const float4 traced = Traced[id];
    const float hit = saturate(traced.a);
    const float depth = TracedDepth[id];
    float3 color = traced.rgb;
    if (FogEnabled && hit > 0.0 && depth < 1.0)
        color = ApplyFogAt(color, uv, depth);

    // One non-finite pixel would spread through the history
    color = lerp(scene, color, hit);
    Color[id] = float4(IsFinite(color) ? color : 0.0, 1.0);
    MotionVectors[id] = lerp(SceneMotionVectors[scenePixel].xy, TracedMotionVectors[id].xy, hit);
}
