#ifndef RAYTRACINGDATA_HLSL
#define RAYTRACINGDATA_HLSL

#include "Interop.h"
#include "Interop/Light.hlsli"

INTEROP_STRUCT(SubSurfaceScattering, 16)
{
    uint SampleCount;
    float MaxSampleRadius;
    uint MaterialOverride;
    uint EnableTransmission;
    float3 TransmissionColorOverride;
    float ScaleOverride;
    float3 ScatteringColorOverride;
    float AnisotropyOverride; 
};
VALIDATE_CBUFFER(SubSurfaceScattering, 16);

INTEROP_STRUCT(RaytracingData, 16)
{
    float PixelConeSpreadAngle;
    float TexLODBias;
    uint NumLights;
    uint NumDirectionalLights;
    float2 Roughness;
    float2 Metalness;
    float Emissive;
    float Effect;
    float Sky;
    float Directional;
    float WaterAbsorptionScale;
    uint EnableReSTIRGI;
    uint NumMeshes;
    float Point; 
    INTEROP_DATA_TYPE(Light) DirectionalLight;
    INTEROP_DATA_TYPE(Light) DirectionalLight2;
    SubSurfaceScattering SubSurfaceScattering;
    float4 HitDistSettings;
    float3 WaterObjectUV;
    uint NumInstances;
    float2 WaterDisplacementPosition;
    float ResolutionScale;
    float HairAzimuthalRoughness;
#if defined(FALLOUT4)
    // Terminal and Pip-Boy screen render target and its world attached menu parameters
    uint MenuScreenTexture;
    half MenuScreenDiffuse;
    half MenuScreenEmit;
    half MenuScreenGlassDepth;
    half MenuScreenRefraction;
    float Pad2;
    // LOD land and objects inside this axis-aligned ellipsoid are discarded, as raster's clip volume does
    float3 LODClipVolumeCenter;
    uint LODClipVolumeActive;
    float3 LODClipVolumeRadii;
    float Pad3;
#endif
};
VALIDATE_CBUFFER(RaytracingData, 16);

#endif