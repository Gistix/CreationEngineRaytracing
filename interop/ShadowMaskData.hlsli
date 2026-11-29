#ifndef SHADOWMASKDATA_HLSLI
#define SHADOWMASKDATA_HLSLI

#include "Interop.h"

// Engine shadow mask channels (BSShadowLight::maskIndex, R/G/B/A).
// A channel holds a light buffer index, or one of the sentinels below.
namespace ShadowMaskChannel
{
    static const uint Count = 4;
    static const uint Unused = 0xFFFFFFFF;
    static const uint Directional = 0xFFFFFFFE;
}

INTEROP_STRUCT(ShadowMaskData, 16)
{
    uint4 Channels;
    uint2 OutputSize;           // Dynamic resolution region of the engine shadow mask
    float SunRayLength;
    float OpaqueDistance;       // Beyond this view distance shadow rays skip alpha testing
    float LightRayBias;         // Shortens local light rays so the light's own fixture doesn't occlude it
    float NormalBias;           // Ray origin offset along the depth normal, per unit of view distance
    float2 Pad;
};
VALIDATE_CBUFFER(ShadowMaskData, 16);

#endif
