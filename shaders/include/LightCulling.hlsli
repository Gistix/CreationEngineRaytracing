#ifndef LIGHT_CULLING_HLSLI
#define LIGHT_CULLING_HLSLI

#include "interop/Light.hlsli"

// Mirrors BLASCluster::UpdateInstanceLightData's conservative tests.
bool LightAffectsSphere(Light light, float4 bound)
{
    if ((light.Flags & LightFlags::Active) == 0)
        return false;

    if (light.Type == LightType::Directional)
        return true;

    const float3 center = bound.xyz;
    const float boundRadius = bound.w;

    const float3 toCenter = center - light.Position;
    const float dist = length(toCenter);

    // Sphere vs light radius
    if (dist - boundRadius > light.Radius)
        return false;

    // Sphere vs spot cone (conservative): the bound must reach the cone frustum.
    // CosOuterAngle is the half-angle cosine, matching the shader's smoothstep.
    if (light.Type == LightType::Spot)
    {
        const float distAlong = dot(toCenter, light.Direction);

        // Entirely behind the light's apex plane
        if (distAlong < -boundRadius)
            return false;

        // cosOuter <= 0 means the cone is a hemisphere or wider - nothing to cull
        const float cosOuter = clamp(light.CosOuterAngle, -1.0f, 1.0f);
        if (cosOuter > 0.0f)
        {
            const float perpDist = length(toCenter - light.Direction * distAlong);
            const float coneRadius = max(distAlong, 0.0f) * tan(acos(cosOuter));
            if (perpDist - boundRadius > coneRadius)
                return false;
        }
    }

    return true;
}

#endif // LIGHT_CULLING_HLSLI
