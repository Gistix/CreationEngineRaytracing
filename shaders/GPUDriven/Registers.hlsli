#ifndef GPU_DRIVEN_REGISTERS_HLSLI
#define GPU_DRIVEN_REGISTERS_HLSLI

// One binding layout for every GPU driven raster pipeline (depth, alpha tested depth, deferred G-buffer).
// Mirrors GBufferRaster.hlsl so SurfaceMaker's raster path finds its resources, plus the view list.

#include "interop/CameraData.hlsli"
#include "interop/RaytracingData.hlsli"
#include "interop/SharedData.hlsli"
#include "interop/RasterView.hlsli"

#include "interop/Vertex.hlsli"
#include "interop/Triangle.hlsli"
#include "interop/Mesh.hlsli"
#include "interop/Properties.hlsli"
#include "interop/Instance.hlsli"
#include "interop/Transform.hlsli"
#include "include/Vulkan.hlsli"

ConstantBuffer<CameraData>        Camera           : register(b0);
ConstantBuffer<RaytracingData>    Raytracing       : register(b1);
ConstantBuffer<FeatureData>       Features         : register(b2);

// DrawIndex is written per draw by the indirect command signature, ViewIndex keeps the last setPushConstants value
struct DrawConstants
{
    uint DrawIndex;
    uint ViewIndex;
};
VK_PUSH_CONSTANT ConstantBuffer<DrawConstants> Draw : register(b3);

StructuredBuffer<Instance>        Instances        : register(t0);
StructuredBuffer<Mesh>            Meshes           : register(t1);
StructuredBuffer<Transform>       Transforms       : register(t2);
ByteAddressBuffer                 PropertiesBuffer : register(t3);
ByteAddressBuffer                 MeshSlotRemap    : register(t4);
StructuredBuffer<Transform>       InstanceTransforms : register(t9);
StructuredBuffer<RasterView>      Views            : register(t10);

Texture2D<float4>                 WaterFlowMap         : register(t5);
Texture2D<float4>                 WaterDisplacementMap : register(t6);
Texture2D<float4>                 ProjNoiseMap         : register(t7);
Texture2D<float4>                 SkinDetailNormal     : register(t8);

ByteAddressBuffer                 Indices[]        : register(t0, space1);
ByteAddressBuffer                 Vertices[]       : register(t0, space2);
ByteAddressBuffer                 Materials[]      : register(t0, space3);
Texture2D<float4>                 Textures[]       : register(t0, space4);
VK_BINDING(5, 0) StructuredBuffer<float3> PrevPositions[]    : register(t0, space6);
VK_BINDING(6, 0) TextureCube<float4>      CubeTextures[]     : register(t0, space7);
VK_BINDING(7, 0) StructuredBuffer<float4> DynamicPositions[] : register(t0, space8);

SamplerState                      DefaultSampler   : register(s0);
SamplerState                      ClampSampler     : register(s1);
SamplerState                      PointWrapSampler : register(s2);

// Engine jitter in NDC from the pixel jitter UpdateJitter receives.
// Inverse of the caller's conversion (Community Shaders PathTracing: px = (-offsetX * width / 2, offsetY * height / 2)).
// TODO: verify against a capture that the prepass WorldToClip carries exactly this offset.
float2 JitterNDC()
{
    return float2(-2.0f * Camera.Jitter.x / (float)Camera.ScreenSize.x, 2.0f * Camera.Jitter.y / (float)Camera.ScreenSize.y);
}

// precise: the depth prepass and the G-buffer pass (depth EQUAL) are separate shaders and must produce the same depth
float4 ViewClipPosition(RasterView view, float3 worldPosition)
{
    precise float4 clip = mul(view.ViewProj, float4(worldPosition - Camera.Position, 1.0f));

    if (view.Flags & RasterViewFlags::Main)
        clip.xy += JitterNDC() * clip.w;

    return clip;
}

#endif // GPU_DRIVEN_REGISTERS_HLSLI
