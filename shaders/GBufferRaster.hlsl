#include "interop/CameraData.hlsli"
#include "interop/RaytracingData.hlsli"
#include "interop/SharedData.hlsli"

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

struct DrawConstants
{
    uint DrawIndex;
};
VK_PUSH_CONSTANT ConstantBuffer<DrawConstants> Draw : register(b3);

StructuredBuffer<Instance>        Instances        : register(t0);
StructuredBuffer<Mesh>            Meshes           : register(t1);
StructuredBuffer<Transform>       Transforms       : register(t2);
ByteAddressBuffer                 PropertiesBuffer : register(t3);
ByteAddressBuffer                 MeshSlotRemap    : register(t4);
StructuredBuffer<Transform>       InstanceTransforms : register(t9);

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

#include "include/Surface.hlsli"
#include "include/SurfaceMaker.hlsli"

#include "include/RasterGeometry.hlsli"

struct VertexOut
{
    float4 Position      : SV_POSITION;
    float3 WorldPosition : POSITION;
    float2 TexCoord      : TEXCOORD;
    float3 Normal        : NORMAL;
    float3 Tangent       : TANGENT;
    float3 Bitangent     : BITANGENT;
    float4 Color         : COLOR0;
    float4 LandBlend0    : COLOR1;
    float4 LandBlend1    : COLOR2;  
    nointerpolation uint GeometrySlot : GEOMETRYSLOT;
    nointerpolation uint MeshIndex : MESHINDEX;
    float4 CurrentClip  : CURRCLIP;
    float4 PreviousClip : PREVCLIP;
};

VertexOut MainVS(in uint vertexID : SV_VertexID, in uint instanceID : SV_InstanceID)
{
    VertexOut o;

    const RasterVertex rv = FetchRasterVertex(Draw.DrawIndex, vertexID, instanceID);
    const RasterAttributes attributes = GetRasterAttributes(rv);

    float4 clipSpacePosition = mul(Camera.ViewProj, float4(rv.WorldPosition - Camera.Position, 1.0));
    float4 prevClipSpacePosition = mul(Camera.PrevViewProj, float4(rv.PrevWorldPosition - Camera.PositionPrev, 1.0));

    o.Position = clipSpacePosition;
    o.WorldPosition = rv.WorldPosition;
    o.TexCoord = rv.Vertex.Texcoord0;
    o.Normal = attributes.Normal;
    o.Tangent = attributes.Tangent;
    o.Bitangent = attributes.Bitangent;
    o.Color = attributes.Color;
    o.LandBlend0 = attributes.LandBlend0;
    o.LandBlend1 = attributes.LandBlend1;
    o.GeometrySlot = rv.GeometrySlot;
    o.MeshIndex = rv.MeshSlot;

    o.CurrentClip = clipSpacePosition;
    o.PreviousClip = prevClipSpacePosition;
    
    return o;
}

struct PixelOut
{
 	float2 MotionVectors    : SV_TARGET0;   
	float4 Albedo           : SV_TARGET1;
 	float4 NormalRoughness  : SV_TARGET2;
 	float4 EmissiveMetallic : SV_TARGET3;
};

PixelOut MainPS(in VertexOut i)
{
    PixelOut o;
    
    Mesh mesh = Meshes[NonUniformResourceIndex(i.GeometrySlot)];
    Properties props = PropertiesBuffer.Load<Properties>(i.MeshIndex * sizeof(Properties));
 
    Surface surface = SurfaceMaker::make(i.WorldPosition, i.TexCoord, i.Normal, i.Tangent, i.Bitangent, i.Color, i.LandBlend0, i.LandBlend1, mesh, props);
    
    if (props.AlphaFlags & AlphaFlags::Test && surface.Alpha < props.AlphaThreshold)
        discard;

    const float2 currNDC = i.CurrentClip.xy / i.CurrentClip.w;
    const float2 prevNDC = i.PreviousClip.xy / i.PreviousClip.w;
 
    o.MotionVectors = (prevNDC - currNDC) * float2(0.5f, -0.5f);
    o.Albedo = float4(surface.Albedo, 1.0f);
    o.NormalRoughness = float4(surface.Normal, surface.Roughness);
    o.EmissiveMetallic = float4(surface.Emissive, surface.Metallic);
    
    return o;
}
