// Replaces the raster scene with the path traced one wherever a primary ray hit (Traced.a is 1).
// The game's deferred composite already fogged the raster scene, so the traced color gets the same fog.
#include "IsFinite.hlsli"
#include "SceneConstants.hlsli"

Texture2D<float4> Traced : register(t0);
Texture2D<float4> Scene : register(t1);
Texture2D<float> TracedDepth : register(t2);
RWTexture2D<float4> Output : register(u0);

// Height and distance fog of the game's BSDFComposite
float3 ApplyFog(float3 color, float3 toPoint, float height)
{
    const float viewDistance = max(length(toPoint), 1e-4);
    const float distanceRamp = viewDistance * FogDistanceAndLowHeightRamps.x - FogDistanceAndLowHeightRamps.z;
    const float distanceFactor = saturate(distanceRamp);
    const float2 heightWeights = saturate(height.xx * FogHeightRamps.xy - FogHeightRamps.zw);
    const float heightWeight = lerp(heightWeights.x, heightWeights.y, distanceFactor);

    float clampValue = FogColor1.w;
    if (distanceRamp > 0.75)
        clampValue = min(clampValue + (distanceFactor - 0.75) * 4.0 * (1.0 - clampValue), 1.0);

    const float nearEscape = distanceRamp < 0.015 ? distanceFactor * 66.666672 : 1.0;
    const float intensity = min(pow(distanceFactor, FogColor0.w), clampValue);
    const float density = 1.0 - heightWeight + heightWeight * FogColor2.w;
    const float amount = intensity * density * nearEscape;

    const float3 lowColor = lerp(FogColor0.rgb, FogColor2.rgb, intensity);
    const float3 highColor = lerp(FogColor1.rgb, FogColor3.rgb, intensity);
    float3 fogColor = lerp(lowColor, highColor, heightWeight);

    const float sunFactor = pow(max(dot(toPoint / viewDistance, SunDirection.xyz), 0.0), SunColor.w) * SunDirection.w;
    fogColor = lerp(fogColor, SunColor.rgb, sunFactor);

    // Thin fog desaturates towards the scene's luminance
    if (amount < FogColor1.w) {
        const float gray = dot(color, (1.0 / 3.0).xxx);
        fogColor = lerp(fogColor, gray.xxx, gray);
    }

    return lerp(color, fogColor, amount);
}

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

    if (any(id >= TraceExtent)) {
        Output[id] = scene;
        return;
    }

    const float4 traced = Traced[id];
    const float depth = TracedDepth[id];
    float3 color = traced.rgb;

    if (FogEnabled && traced.a > 0.0 && depth < 1.0) {
        const float2 uv = (float2(id) + 0.5) / float2(TraceExtent);
        const float4 relative = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), ClipToCameraRelative);
        const float3 position = relative.xyz / relative.w;
        color = ApplyFog(color, position - CameraRelative.xyz, position.z + CameraRelative.w);
    }

    Output[id] = float4(lerp(scene.rgb, color, saturate(traced.a)), scene.a);
}
