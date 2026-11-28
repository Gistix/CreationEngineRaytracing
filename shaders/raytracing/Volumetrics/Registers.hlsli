#ifndef VOLUMETRICS_REGISTERS_HLSLI
#define VOLUMETRICS_REGISTERS_HLSLI

// Mirrors the scene bindings of GlobalIllumination/Registers.hlsli (names are shared with the
// shadow ray / transparency includes), plus the volumetric visibility resources.
// Keep in sync with VolumetricVisibility::CreatePipeline.

#include "interop/CameraData.hlsli"
#include "interop/RaytracingData.hlsli"
#include "interop/SharedData.hlsli"
#include "interop/VolumetricData.hlsli"

#include "interop/Vertex.hlsli"
#include "interop/Triangle.hlsli"
#include "interop/Mesh.hlsli"
#include "interop/Instance.hlsli"
#include "interop/Transform.hlsli"
#include "interop/Light.hlsli"

#include "include/Vulkan.hlsli"

ConstantBuffer<CameraData>                  Camera                      : register(b0);
ConstantBuffer<RaytracingData>              Raytracing                  : register(b1);
ConstantBuffer<FeatureData>                 Features                    : register(b2);
ConstantBuffer<VolumetricData>              Volumetric                  : register(b4);

VK_STORAGE_FORMAT("rg16f") RWTexture3D<float2> VolumeOutput             : register(u0);
VK_STORAGE_FORMAT("r32f")  RWTexture2D<float>  TileMaxDepth             : register(u1);
RWStructuredBuffer<uint>                    ClusterLightIndices         : register(u2);
RWStructuredBuffer<uint>                    ClusterLightCounts          : register(u3);

RaytracingAccelerationStructure             Scene                       : register(t0);
Texture2D<float4>                           SkyHemisphere               : register(t1);
Texture2D<float4>                           WaterFlowMap                : register(t2);
StructuredBuffer<Light>                     Lights                      : register(t3);
StructuredBuffer<Instance>                  Instances                   : register(t4);
StructuredBuffer<Mesh>                      Meshes                      : register(t5);

Texture2D<float>                            Depth                       : register(t6); // RENDER_TARGETS_DEPTHSTENCIL::kMAIN - R32

Texture2D<float4>                           WaterDisplacementMap        : register(t13);
Texture2D<float4>                           SkinDetailNormal            : register(t14);
Texture2D<float4>                           ProjNoiseMap                : register(t15);
StructuredBuffer<Transform>                 Transforms                  : register(t16);
StructuredBuffer<uint>                      InstanceLightList           : register(t17);
StructuredBuffer<uint>                      PrecomputedSobolBuffer      : register(t18);
ByteAddressBuffer                           MeshSlotRemap               : register(t19);
ByteAddressBuffer                           PropertiesBuffer            : register(t20);
StructuredBuffer<Transform>                 InstanceTransforms          : register(t23);
Texture3D<float2>                           VolumeHistory               : register(t24);

#define SOBOL_PRECOMPUTED_BUFFER PrecomputedSobolBuffer

ByteAddressBuffer                           Indices[]                   : register(t0, space1);
ByteAddressBuffer                           Vertices[]                  : register(t0, space2);
ByteAddressBuffer                           Materials[]                 : register(t0, space3);
Texture2D<float4>                           Textures[]                  : register(t0, space4);

VK_BINDING(5, 0) TextureCube<float4>      CubeTextures[]     : register(t0, space7);
VK_BINDING(6, 0) StructuredBuffer<float4> DynamicPositions[] : register(t0, space8);

SamplerState                                DefaultSampler              : register(s0);
SamplerState                                ClampSampler                : register(s1);
SamplerState                                PointWrapSampler            : register(s2);

#endif // VOLUMETRICS_REGISTERS_HLSLI
