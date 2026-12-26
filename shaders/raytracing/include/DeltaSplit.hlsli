#ifndef DELTA_SPLIT_HLSLI
#define DELTA_SPLIT_HLSLI

#include "raytracing/include/AdvancedSettings.hlsli"
#include "raytracing/include/Materials/BSDF.hlsli"

// Water and glass trace their reflection and refraction separately instead of picking one at random
#if defined(STABLE_PLANES) && !(defined(SHARC) && SHARC_UPDATE) && LIGHTING_MODE != LIGHTING_MODE_DIFFUSE
#   define DELTA_SPLIT 1

// Lobes weaker than this aren't worth a path of their own
static const float kDeltaSplitMinThroughput = 0.01f;

// Further water and glass surfaces each side follows before one of them is dropped
static const uint kDeltaSplitMaxInterfaces = 2;

// The refraction is given up once the water absorbed this much of it
static const float kDeltaSplitMinRefraction = 0.001f;

BSDFSample MakeDeltaSample(float3 direction, float3 weight, LobeType lobe)
{
    BSDFSample bsdfSample = (BSDFSample)0;
    bsdfSample.wo = direction;
    bsdfSample.weight = weight;
    bsdfSample.lobe = (uint)lobe;
    bsdfSample.lobeP = 1.0f;
    return bsdfSample;
}
#endif

#endif // DELTA_SPLIT_HLSLI
