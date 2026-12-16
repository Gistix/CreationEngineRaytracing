#ifndef RESTIRDI_REGISTERS_HLSLI
#define RESTIRDI_REGISTERS_HLSLI

// Mirrors the scene bindings of Pathtracing/Registers.hlsli (names are shared with the shadow
// ray / transparency includes), plus the ReSTIR DI resources.
// Keep in sync with ReSTIRDIPass::CreateBindingLayout.

#include "interop/CameraData.hlsli"
#include "interop/RaytracingData.hlsli"
#include "interop/SharedData.hlsli"
#include "interop/ReSTIRDIData.hlsli"
#include "interop/DISurfaceData.hlsli"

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
ConstantBuffer<ReSTIRDIData>                ReSTIRDI                    : register(b4);

RWStructuredBuffer<RTXDI_PackedDIReservoir> DIReservoirs                : register(u0);
VK_STORAGE_FORMAT("rgba16f") RWTexture2D<float4> Output                 : register(u1);

#if defined(NRD)
VK_STORAGE_FORMAT("rgba16f") RWTexture2D<float4> DiffuseRadiance        : register(u2);
VK_STORAGE_FORMAT("rgba16f") RWTexture2D<float4> SpecularRadiance       : register(u3);
#endif

RaytracingAccelerationStructure             Scene                       : register(t0);
Texture2D<float4>                           SkyHemisphere               : register(t1);
Texture2D<float4>                           WaterFlowMap                : register(t2);
StructuredBuffer<Light>                     Lights                      : register(t3);
StructuredBuffer<Instance>                  Instances                   : register(t4);
StructuredBuffer<Mesh>                      Meshes                      : register(t5);

StructuredBuffer<DISurfaceData>             DISurfaces                  : register(t6);
StructuredBuffer<uint2>                     LightRemap                  : register(t7);  // x = previous to current, y = current to previous
Buffer<float2>                              NeighborOffsets             : register(t8);
Texture2D<float4>                           MotionVectors               : register(t9);

#if defined(NRD)
Texture2D<float3>                           DiffuseFactor               : register(t10);
Texture2D<float3>                           SpecularFactor              : register(t11);
#endif

Texture2D<float4>                           WaterDisplacementMap        : register(t13);
Texture2D<float4>                           SkinDetailNormal            : register(t14);
Texture2D<float4>                           ProjNoiseMap                : register(t15);
StructuredBuffer<Transform>                 Transforms                  : register(t16);
StructuredBuffer<uint>                      InstanceLightList           : register(t17);
StructuredBuffer<uint>                      PrecomputedSobolBuffer      : register(t18);
ByteAddressBuffer                           MeshSlotRemap               : register(t19);
ByteAddressBuffer                           PropertiesBuffer            : register(t20);
StructuredBuffer<Transform>                 InstanceTransforms          : register(t23);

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

// Macros required by RTXDI before including its headers
#define RTXDI_LIGHT_RESERVOIR_BUFFER DIReservoirs
#define RTXDI_NEIGHBOR_OFFSETS_BUFFER NeighborOffsets
#define RTXDI_ENABLE_BOILING_FILTER 1
#define RTXDI_BOILING_FILTER_GROUP_SIZE 8
#define RTXDI_ENABLE_STORE_RESERVOIR 1
// No shadow rays during reuse
#define RTXDI_ALLOWED_BIAS_CORRECTION RTXDI_BIAS_CORRECTION_BASIC

#endif // RESTIRDI_REGISTERS_HLSLI
