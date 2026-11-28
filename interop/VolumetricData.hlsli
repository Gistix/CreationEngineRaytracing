#ifndef VOLUMETRICDATA_HLSLI
#define VOLUMETRICDATA_HLSLI

#include "Interop.h"

namespace VolumetricFlags
{
    static const uint HistoryValid = (1 << 0);
    static const uint Sun = (1 << 1);
    static const uint LocalLights = (1 << 2);
    static const uint DepthCulling = (1 << 3);
    static const uint HalfRate = (1 << 4);
}

// Froxel grid of the ray-traced volumetric visibility volume.
// Layout mirrors Community Shaders' exponential height fog grid (screen / pixel size, exponential Z).
INTEROP_STRUCT(VolumetricData, 16)
{
    uint3 GridSize;
    uint Flags;
    float3 InvGridSize;
    float HistoryWeight;
    float3 GridZParams;         // x: scale, y: offset, z: depth distribution scale
    uint PixelSize;             // Screen pixels per froxel (XY)
    uint3 ClusterSize;          // Light culling clusters (grid / ClusterDivisor)
    uint NumLights;
    uint3 ClusterDivisor;
    uint MaxLightsPerCluster;
    float SunRayLength;
    float OpaqueDistance;       // Beyond this view distance shadow rays skip alpha testing
    float ScatteringAnisotropy; // Henyey-Greenstein g, used to weight local light selection
    float LightRayBias;         // Shortens local light rays so the light's own fixture doesn't occlude it
};
VALIDATE_CBUFFER(VolumetricData, 16);

#endif
