#ifndef DI_SURFACE_DATA_HLSLI
#define DI_SURFACE_DATA_HLSLI

// Primary surface and initial light candidate for ReSTIR DI.
// Written by the path tracer into a ping-pong StructuredBuffer (one plane per frame).
// Separate from PackedSurfaceData: with stable planes, ReSTIR GI stores the first scattering
// surface, which isn't always the one lit by the primary hit.

#ifdef __cplusplus
#include <cstdint>
#else
#include "interop/PackedSurfaceData.hlsli"
#define uint32_t uint
#endif

struct DISurfaceData
{
#ifdef __cplusplus
    float    posW[3];
#else
    float3   posW;
#endif
    uint32_t packedNormal;
    uint32_t packedGeomNormal;
    uint32_t packedFaceNormal;
    uint32_t packedViewDir;
    uint32_t diffuseAlbedo;    // R11G11B10 unorm
    uint32_t specularF0;       // R11G11B10 unorm
    uint32_t roughMetallic;    // fp16 roughness | fp16 metallic
    uint32_t material;         // low 16: material feature, high 16: material type
    uint32_t throughput;       // R11G11B10 unorm, from the camera to the surface
    float    viewDepth;        // Linear view depth, negative = not handled by ReSTIR DI
    uint32_t lightIndex;       // Initial candidate, DI_INVALID_LIGHT when there is none
    float    lightWeight;      // Inverse probability of the initial candidate
    uint32_t pad;
};

#ifdef __cplusplus

static_assert(sizeof(DISurfaceData) == 64, "DISurfaceData must be 64 bytes");

#else

#undef uint32_t

static const uint DI_INVALID_LIGHT = 0xFFFFFFFFu;

uint DI_GetSurfaceIndex(uint2 pixel, uint2 size, uint frameIndex, bool previousFrame)
{
    const uint plane = (frameIndex + (previousFrame ? 1 : 0)) % 2;
    return plane * (size.x * size.y) + pixel.y * size.x + pixel.x;
}

DISurfaceData DI_EmptySurface()
{
    DISurfaceData d = (DISurfaceData)0;
    d.viewDepth = -1.0f;
    d.lightIndex = DI_INVALID_LIGHT;
    return d;
}

bool DI_IsEmpty(DISurfaceData d)
{
    return d.viewDepth < 0.0f;
}

#endif // __cplusplus
#endif // DI_SURFACE_DATA_HLSLI
