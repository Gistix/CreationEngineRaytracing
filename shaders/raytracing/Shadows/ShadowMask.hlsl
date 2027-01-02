// Ray-traced replacement for the engine's screen-space shadow mask (kSHADOW_MASK).
// Fallout 4 has no such mask: the output is our own texture with the sun in .x, which the host's sun pass reads.
//
// Each RGBA channel belongs to one engine shadow light (BSShadowLight::maskIndex): the sun or a
// local shadow-casting light. Community Shaders reads the channels unchanged (the sun from .x,
// Light Limit Fix lights through shadowLightIndex), so only the visibility source changes.
// Hard shadows: one ray per channel toward the sun direction or the light's center.

#include "raytracing/Shadows/Registers.hlsli"

#include "include/Common.hlsli"
#include "raytracing/include/Common.hlsli"
#include "raytracing/include/Payload.hlsli"
#include "raytracing/include/Geometry.hlsli"

#include "raytracing/include/Materials/TexLODHelpers.hlsli"

#include "include/Surface.hlsli"
#include "include/SurfaceMaker.hlsli"

#include "include/Lighting.hlsli"

#include "raytracing/include/Transparency.hlsli"
#include "raytracing/include/Rays.hlsli"

#if defined(FALLOUT4)
#   define FP_RAY_LENGTH (256.0f) // Game units, past any first person model
#   define FP_RAY_BIAS (0.1f)
#endif

float TraceSun(float3 origin, uint rayFlags, inout uint randomSeed)
{
    if (Raytracing.NumDirectionalLights == 0)
        return 1.0f;

    const float3 transmission = TraceRayShadowFromPoint(Scene, origin, Raytracing.DirectionalLight.Direction, 0.0f, ShadowMask.SunRayLength, rayFlags, randomSeed);
    return dot(transmission, 1.0f / 3.0f);
}

float TraceLocalLight(uint lightIndex, float3 origin, uint rayFlags, inout uint randomSeed)
{
    const Light light = Lights[lightIndex];

    if ((light.Flags & LightFlags::Active) == 0)
        return 1.0f;

    const float3 toLight = light.Position - origin;
    const float distance = length(toLight);

    // Outside the light's reach the mask value doesn't matter, skip the ray
    if (distance >= float(light.Radius) || distance < 1e-3f)
        return 1.0f;

    const float3 direction = toLight / distance;

    // The vanilla spot mask only covers the light's frustum: outside the cone is dark
    float cone = 1.0f;
    if (light.Type == LightType::Spot)
    {
        const float cosAngle = dot(-direction, light.Direction);
        cone = smoothstep(light.CosOuterAngle, lerp(light.CosOuterAngle, 1.0f, 0.1f), cosAngle);
        if (cone <= 0.0f)
            return 0.0f;
    }

    const float tmax = distance - ShadowMask.LightRayBias;
    if (tmax <= 0.0f)
        return cone;

    const float3 transmission = TraceRayShadowFromPoint(Scene, origin, direction, 0.0f, tmax, rayFlags, randomSeed);
    return dot(transmission, 1.0f / 3.0f) * cone;
}

[numthreads(8, 8, 1)]
void Main(uint3 DTid : SV_DispatchThreadID)
{
    const uint2 outputPixel = DTid.xy;
    if (any(outputPixel >= ShadowMask.OutputSize))
        return;

    // The engine mask can be smaller than the depth buffer (iShadowMaskQuarter)
    const uint2 pixel = min(uint2((float2(outputPixel) + 0.5f) * float2(Camera.RenderSize) / float2(ShadowMask.OutputSize)), Camera.RenderSize - 1);

    const float depth = GameDepthToClipDepth(Depth[pixel]);

#if defined(FALLOUT4)
    // First person has its own depth range and projection, but its model in the scene lines up with the screen:
    // find the surface with a camera ray instead
    if (ScreenToViewDepth(depth, Camera.CameraData) < FP_VIEW_Z)
    {
        uint seed = InitRandomSeed(pixel, Camera.RenderSize, Camera.FrameIndex);

        RayDesc ray = SetupPrimaryRay(pixel, Camera.RenderSize, Camera);
        ray.TMax = FP_RAY_LENGTH;

        const Payload payload = TraceRayStandard(Scene, ray, seed, true);

        float sun = 1.0f;
        if (payload.hitDistance > 0.0f)
            sun = TraceSun(ray.Origin + ray.Direction * (payload.hitDistance - FP_RAY_BIAS), RAY_FLAG_NONE, seed);

        ShadowMaskOutput[outputPixel] = float4(sun, 1.0f, 1.0f, 1.0f);
        return;
    }
#endif

    if (depth >= SKY_Z)
    {
        ShadowMaskOutput[outputPixel] = 1.0f;
        return;
    }

    const float3 positionWS = GetWorldPosition(pixel, depth);
    const float3 toCamera = Camera.Position - positionWS;
    const float viewDistance = length(toCamera);

    // Depth-derived face normal, oriented toward the camera
    float3 normal = ComputeNormalImproved(Depth, float2(pixel), int2(pixel));
    if (dot(normal, toCamera) < 0.0f)
        normal = -normal;

    const float3 origin = positionWS + normal * (ShadowMask.NormalBias * max(viewDistance, 1.0f));

    const uint rayFlags = viewDistance > ShadowMask.OpaqueDistance ? RAY_FLAG_FORCE_OPAQUE : RAY_FLAG_NONE;

    uint randomSeed = InitRandomSeed(pixel, Camera.RenderSize, Camera.FrameIndex);

    float4 visibility = 1.0f;

    [unroll]
    for (uint channel = 0; channel < ShadowMaskChannel::Count; channel++)
    {
        const uint entry = ShadowMask.Channels[channel];

        if (entry == ShadowMaskChannel::Unused)
            continue;

        visibility[channel] = entry == ShadowMaskChannel::Directional ?
            TraceSun(origin, rayFlags, randomSeed) :
            TraceLocalLight(entry, origin, rayFlags, randomSeed);
    }

    ShadowMaskOutput[outputPixel] = visibility;
}
