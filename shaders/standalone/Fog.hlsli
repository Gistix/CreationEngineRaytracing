#ifndef STANDALONE_FOG_HLSLI
#define STANDALONE_FOG_HLSLI

#include "SceneConstants.hlsli"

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

// uv is unjittered
float3 ApplyFogAt(float3 color, float2 uv, float depth)
{
    const float4 relative = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), ClipToCameraRelative);
    const float3 position = relative.xyz / relative.w;
    return ApplyFog(color, position - CameraRelative.xyz, position.z + CameraRelative.w);
}

#endif
