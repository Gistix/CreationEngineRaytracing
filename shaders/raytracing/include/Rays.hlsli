#ifndef RAYS_HLSL
#define RAYS_HLSL

#include "raytracing/include/SER.hlsli"
#include "raytracing/include/RayOffset.hlsli"

#include "include/Surface.hlsli"
#include "include/Common.hlsli"
#include "raytracing/include/Common.hlsli"
#include "raytracing/include/ShadowPayload.hlsli"

#include "raytracing/include/Transparency.hlsli"

#ifndef RAY_FLAGS
#   define RAY_FLAGS (RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | RAY_FLAG_CULL_BACK_FACING_TRIANGLES)
#endif

#define FRUSTUM_CULLED_MASK (1 << 2)

#ifndef INSTANCE_MASK
#   define INSTANCE_MASK (0x7F) // InstanceMask::All, leaves the decal boxes out
#endif

#if defined(ENABLE_OMM) && ENABLE_OMM && !defined(__spirv__)
#   ifndef RAYQUERY_FLAG_ALLOW_OPACITY_MICROMAPS
#       define RAYQUERY_FLAG_ALLOW_OPACITY_MICROMAPS 0x01
#   endif
#   define RAY_QUERY_OMM_FLAG RAYQUERY_FLAG_ALLOW_OPACITY_MICROMAPS
#else
#   define RAY_QUERY_OMM_FLAG 0
#endif

Payload TraceRayOpaque(RaytracingAccelerationStructure scene, RayDesc ray, inout uint randomSeed)
{
    Payload payload;
    payload.Init(randomSeed);

#if USE_RAY_QUERY
#if RAY_QUERY_OMM_FLAG
    RayQuery<RAY_FLAGS | RAY_FLAG_FORCE_OPAQUE, RAY_QUERY_OMM_FLAG> rayQuery;
#else
    RayQuery<RAY_FLAGS | RAY_FLAG_FORCE_OPAQUE> rayQuery;
#endif
    rayQuery.TraceRayInline(scene, RAY_FLAG_NONE, INSTANCE_MASK, ray);

    while (rayQuery.Proceed())
    {
        if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            if (ConsiderTransparentMaterial(
                rayQuery.CandidateInstanceID(),
                rayQuery.CandidateGeometryIndex(),
                rayQuery.CandidatePrimitiveIndex(),   
                rayQuery.CandidateTriangleBarycentrics(),
                rayQuery.WorldRayOrigin() + rayQuery.WorldRayDirection() * rayQuery.CandidateTriangleRayT(),
                randomSeed))
            {
                rayQuery.CommitNonOpaqueTriangleHit();
            }
        }
    }

    if (rayQuery.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        payload.SetCommittedHit(
            rayQuery.CommittedRayT(),
            rayQuery.CommittedPrimitiveIndex(),
            rayQuery.CommittedTriangleBarycentrics(),
            rayQuery.CommittedInstanceID(),
            rayQuery.CommittedGeometryIndex());
    }
#else // !USE_RAY_QUERY    
#   if SER_ENABLED
    NvHitObject hitObj = NvTraceRayHitObject(scene, RAY_FLAGS | RAY_FLAG_FORCE_OPAQUE, INSTANCE_MASK, DIFFUSE_RAY_HITGROUP_IDX, 0, DIFFUSE_RAY_MISS_IDX, ray, payload);
    SER_ReorderHitObject(hitObj);
    NvInvokeHitObject(scene, hitObj, payload);
#   else
    TraceRay(scene, RAY_FLAGS | RAY_FLAG_FORCE_OPAQUE, INSTANCE_MASK, DIFFUSE_RAY_HITGROUP_IDX, 0, DIFFUSE_RAY_MISS_IDX, ray, payload);
#   endif
#endif
    
    randomSeed = payload.randomSeed;
    
    return payload;
}

Payload TraceRayStandard(RaytracingAccelerationStructure scene, RayDesc ray, inout uint randomSeed, bool primaryRay = false)
{
    Payload payload;
    payload.Init(randomSeed);

    // We will only trace primary rays against instances in the camera frustum
    const uint instanceInclusionMask = primaryRay ? INSTANCE_MASK & ~FRUSTUM_CULLED_MASK : INSTANCE_MASK;
    
#if USE_RAY_QUERY
#if RAY_QUERY_OMM_FLAG
    RayQuery<RAY_FLAGS, RAY_QUERY_OMM_FLAG> rayQuery;
#else
    RayQuery<RAY_FLAGS> rayQuery;
#endif
    rayQuery.TraceRayInline(scene, RAY_FLAG_NONE, instanceInclusionMask, ray);

    while (rayQuery.Proceed())
    {
        if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            if (ConsiderTransparentMaterial(
                rayQuery.CandidateInstanceID(),
                rayQuery.CandidateGeometryIndex(),
                rayQuery.CandidatePrimitiveIndex(),   
                rayQuery.CandidateTriangleBarycentrics(),
                rayQuery.WorldRayOrigin() + rayQuery.WorldRayDirection() * rayQuery.CandidateTriangleRayT(),
                randomSeed))
            {
                rayQuery.CommitNonOpaqueTriangleHit();
            }
        }
    }

    if (rayQuery.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        payload.SetCommittedHit(
            rayQuery.CommittedRayT(),
            rayQuery.CommittedPrimitiveIndex(),
            rayQuery.CommittedTriangleBarycentrics(),
            rayQuery.CommittedInstanceID(),
            rayQuery.CommittedGeometryIndex());
    }
#else // !USE_RAY_QUERY    
#   if SER_ENABLED
    if (!primaryRay)
    {
        SER_ReorderThread(SER_CalculateRayCoherenceHint(ray.Direction), 8);
        NvHitObject hitObj = NvTraceRayHitObject(scene, RAY_FLAGS, instanceInclusionMask, DIFFUSE_RAY_HITGROUP_IDX, 0, DIFFUSE_RAY_MISS_IDX, ray, payload);
        SER_ReorderHitObject(hitObj);
        NvInvokeHitObject(scene, hitObj, payload);
    }
    else
    {
        TraceRay(scene, RAY_FLAGS, instanceInclusionMask, DIFFUSE_RAY_HITGROUP_IDX, 0, DIFFUSE_RAY_MISS_IDX, ray, payload);
    }
#   else
    TraceRay(scene, RAY_FLAGS, instanceInclusionMask, DIFFUSE_RAY_HITGROUP_IDX, 0, DIFFUSE_RAY_MISS_IDX, ray, payload);
#   endif
#endif
    
    randomSeed = payload.randomSeed;
    
    return payload;
}

// Shadow ray from an arbitrary point (no surface offset), e.g. a participating-media sample.
// rayFlags are added at runtime (e.g. RAY_FLAG_FORCE_OPAQUE to skip alpha testing).
float3 TraceRayShadowRay(RaytracingAccelerationStructure scene, RayDesc ray, uint rayFlags, inout uint randomSeed)
{
    const float3 direction = ray.Direction;

    ShadowPayload shadowPayload;
    shadowPayload.missed = 0.0f;
    shadowPayload.randomSeed = randomSeed;
    shadowPayload.transmission = float3(1.0f, 1.0f, 1.0f);

#if USE_RAY_QUERY
#if RAY_QUERY_OMM_FLAG
    RayQuery<RAY_FLAGS | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, RAY_QUERY_OMM_FLAG> rayQuery;
#else
    RayQuery<RAY_FLAGS | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> rayQuery;
#endif
    rayQuery.TraceRayInline(scene, rayFlags, INSTANCE_MASK, ray);

    while (rayQuery.Proceed())
    {
        if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            if (ConsiderTransparentMaterialShadow(
                rayQuery.CandidateInstanceID(),
                rayQuery.CandidateGeometryIndex(),
                rayQuery.CandidatePrimitiveIndex(),   
                rayQuery.CandidateTriangleBarycentrics(),
                rayQuery.WorldRayOrigin() + rayQuery.WorldRayDirection() * rayQuery.CandidateTriangleRayT(),
                randomSeed,
                direction,
                rayQuery.CandidateTriangleRayT(),
                shadowPayload.transmission))
            {
                rayQuery.CommitNonOpaqueTriangleHit();
            }
        }
    }

    if (rayQuery.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
    {
        shadowPayload.missed = 1.0f;
    }
#else // !USE_RAY_QUERY    
    TraceRay(scene, RAY_FLAGS | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER | rayFlags, INSTANCE_MASK, SHADOW_RAY_HITGROUP_IDX, 0, SHADOW_RAY_MISS_IDX, ray, shadowPayload);
#endif

    randomSeed = shadowPayload.randomSeed;

    return shadowPayload.transmission * shadowPayload.missed;
}

float3 TraceRayShadowFinite(RaytracingAccelerationStructure scene, Surface surface, float3 direction, float tmax, inout uint randomSeed)
{
    RayDesc ray;
    bool hasTransmission = any(surface.TransmissionColor > 0.0f) && dot(surface.FaceNormal, direction) < 0.0f;
#if USE_SIA_INTERPOLATION
    ray.Origin = OffsetRaySIA(surface.Position, surface.FaceNormal, surface.SIAOffset, hasTransmission);
#else
    ray.Origin = OffsetRay(surface.Position, surface.FaceNormal, surface.PositionError, hasTransmission);
#endif
    ray.Direction = direction;
    ray.TMin = 0.0f;
    ray.TMax = tmax;

    return TraceRayShadowRay(scene, ray, RAY_FLAG_NONE, randomSeed);
}

float3 TraceRayShadowFromPoint(RaytracingAccelerationStructure scene, float3 origin, float3 direction, float tmin, float tmax, uint rayFlags, inout uint randomSeed)
{
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = tmin;
    ray.TMax = tmax;

    return TraceRayShadowRay(scene, ray, rayFlags, randomSeed);
}

float3 TraceRayShadow(RaytracingAccelerationStructure scene, Surface surface, float3 direction, inout uint randomSeed)
{
    return TraceRayShadowFinite(scene, surface, direction, SHADOW_RAY_TMAX, randomSeed);
}

Payload SampleSubsurface(RaytracingAccelerationStructure scene, const float3 samplePosition, const float3 surfaceNormal, const float tmax, inout uint randomSeed)
{
    RayDesc ray;
    ray.Origin = samplePosition;
    ray.Direction = -surfaceNormal; // Shooting ray towards the surface
    ray.TMin = 0.0f;
    ray.TMax = tmax;

    Payload payload;
    payload.Init(randomSeed);
#if USE_RAY_QUERY
#if RAY_QUERY_OMM_FLAG
    RayQuery<RAY_FLAGS | RAY_FLAG_CULL_BACK_FACING_TRIANGLES, RAY_QUERY_OMM_FLAG> rayQuery;
#else
    RayQuery<RAY_FLAGS | RAY_FLAG_CULL_BACK_FACING_TRIANGLES> rayQuery;
#endif
    rayQuery.TraceRayInline(scene, RAY_FLAG_NONE, INSTANCE_MASK, ray);

    while (rayQuery.Proceed())
    {
        if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            if (ConsiderTransparentMaterial(
                rayQuery.CandidateInstanceID(),
                rayQuery.CandidateGeometryIndex(),
                rayQuery.CandidatePrimitiveIndex(),   
                rayQuery.CandidateTriangleBarycentrics(),
                rayQuery.WorldRayOrigin() + rayQuery.WorldRayDirection() * rayQuery.CandidateTriangleRayT(),
                randomSeed))
            {
                rayQuery.CommitNonOpaqueTriangleHit();
            }
        }
    }

    if (rayQuery.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        payload.SetCommittedHit(
            rayQuery.CommittedRayT(),
            rayQuery.CommittedPrimitiveIndex(),
            rayQuery.CommittedTriangleBarycentrics(),
            rayQuery.CommittedInstanceID(),
            rayQuery.CommittedGeometryIndex());    
    }
    
#else // !USE_RAY_QUERY    
#   if SER_ENABLED
    NvHitObject hitObj = NvTraceRayHitObject(scene, RAY_FLAGS | RAY_FLAG_CULL_BACK_FACING_TRIANGLES, INSTANCE_MASK, DIFFUSE_RAY_HITGROUP_IDX, 0, DIFFUSE_RAY_MISS_IDX, ray, payload);
    SER_ReorderHitObject(hitObj);
    NvInvokeHitObject(scene, hitObj, payload);
#   else
    TraceRay(scene, RAY_FLAGS | RAY_FLAG_CULL_BACK_FACING_TRIANGLES, INSTANCE_MASK, DIFFUSE_RAY_HITGROUP_IDX, 0, DIFFUSE_RAY_MISS_IDX, ray, payload);
#   endif
#endif
    
    randomSeed = payload.randomSeed;

    return payload;
}

#endif // RAYS_HLSL
