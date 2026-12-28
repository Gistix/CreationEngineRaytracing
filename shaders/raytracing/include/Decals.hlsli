#ifndef DECALS_HLSLI
#define DECALS_HLSLI

#include "include/Surface.hlsli"
#include "raytracing/include/Materials/TexLODHelpers.hlsli"

// InstanceMask::Decal
#define DECAL_INSTANCE_MASK (1 << 7)

// Overlapping decals blended at a hit, the newest ones are kept
#define MAX_DECALS_PER_HIT 4

// Projects the deferred decals that contain the surface onto it, as the game does on its G-buffer (BSDFComposite).
// Runs before the roughness and metallic remaps.
void ApplyDecals(inout Surface surface, float3 rayDir, RayCone rayCone)
{
    uint indices[MAX_DECALS_PER_HIT];
    float3 positions[MAX_DECALS_PER_HIT];
    uint count = 0;

    // Point query: every box that contains the ray origin is a candidate
    RayDesc ray;
    ray.Origin = surface.Position;
    ray.Direction = float3(0.0f, 0.0f, 1.0f);
    ray.TMin = 0.0f;
    ray.TMax = 0.01f;

    RayQuery<RAY_FLAG_SKIP_TRIANGLES> rayQuery;
    rayQuery.TraceRayInline(Scene, RAY_FLAG_NONE, DECAL_INSTANCE_MASK, ray);

    while (rayQuery.Proceed())
    {
        if (rayQuery.CandidateType() != CANDIDATE_PROCEDURAL_PRIMITIVE)
            continue;

        const float3 boxPosition = rayQuery.CandidateObjectRayOrigin();
        if (any(abs(boxPosition) > 0.5f))
            continue;

        const uint index = rayQuery.CandidateInstanceID();

        // Traversal order is arbitrary: sort by index, skipping boxes reported twice
        uint slot = count;
        while (slot > 0 && indices[slot - 1] > index)
            slot--;

        if (slot > 0 && indices[slot - 1] == index)
            continue;

        if (count < MAX_DECALS_PER_HIT)
        {
            for (uint i = count; i > slot; i--)
            {
                indices[i] = indices[i - 1];
                positions[i] = positions[i - 1];
            }
            count++;
        }
        else
        {
            if (slot == 0)
                continue;

            slot--;
            for (uint i = 0; i < slot; i++)
            {
                indices[i] = indices[i + 1];
                positions[i] = positions[i + 1];
            }
        }

        indices[slot] = index;
        positions[slot] = boxPosition;
    }

    if (count == 0)
        return;

    // The angle tests use the surface below all decals
    const float3 faceNormal = dot(surface.FaceNormal, rayDir) > 0.0f ? -surface.FaceNormal : surface.FaceNormal;
    const float3 surfaceNormal = surface.Normal;

    bool applied = false;

    for (uint i = 0; i < count; i++)
    {
        const Decal decal = Decals[indices[i]];

        // Surfaces that face away fade out, unless their geometry faces the projection
        const float geometricFacing = dot(faceNormal, decal.Normal) - 0.3f;
        const float surfaceFacing = dot(surfaceNormal, decal.Normal) - 0.3f;
        const float angleFade = geometricFacing < 0.0f ? saturate(surfaceFacing * 4.0f) : 1.0f;
        if (angleFade <= 0.0f)
            continue;

        const float2 uv = (positions[i].xy + 0.5f) * decal.UVScale + decal.UVOffset;
        const float mipLevel = rayCone.computeLOD(decal.LODConstant, rayDir, faceNormal, true) + Raytracing.TexLODBias;

        const float4 diffuse = Textures[NonUniformResourceIndex(decal.DiffuseTexture)].SampleLevel(ClampSampler, uv, mipLevel);

        float alpha = angleFade * diffuse.a;
        if (alpha < 4.0f / 255.0f)
            continue;
        alpha *= decal.Opacity;

        const float2 normalXY = Textures[NonUniformResourceIndex(decal.NormalTexture)].SampleLevel(ClampSampler, uv, mipLevel).xy * 2.0f - 1.0f;
        const float normalZ = sqrt(saturate(1.0f - dot(normalXY, normalXY)));
        const float3 normal = normalize(normalXY.x * decal.Tangent + normalXY.y * decal.Bitangent + normalZ * decal.Normal);

        const float4 specMask = Textures[NonUniformResourceIndex(decal.SmoothnessSpecMaskTexture)].SampleLevel(ClampSampler, uv, mipLevel);

        surface.Albedo = lerp(surface.Albedo, diffuse.rgb, alpha);
        surface.Normal = lerp(surface.Normal, normal, alpha);
        surface.Roughness = lerp(surface.Roughness, 1.0f - saturate(specMask.y), alpha);
        surface.Metallic = lerp(surface.Metallic, specMask.z, alpha);

        applied = true;
    }

    if (applied)
    {
        surface.Normal = SafeNormalize(surface.Normal);
        CreateOrthonormalBasis(surface.Normal, surface.Tangent, surface.Bitangent);
    }
}

#endif // DECALS_HLSLI
