#if !(defined(SHARC) && SHARC_UPDATE) && DEBUG_TRACE_HEATMAP
#   ifndef NV_HLSL_EXTNS_INCLUDED
#       define NV_HLSL_EXTNS_INCLUDED 1
#       define NV_SHADER_EXTN_SLOT u127
#       define NV_SHADER_EXTN_REGISTER_SPACE space0
#       include "include/nvapi/nvHLSLExtns.h"
#   endif

#   include "include/nvapi/Profiling.hlsli"
#endif

#include "raytracing/Debug/Registers.hlsli"

#include "include/Common.hlsli"
#include "raytracing/include/Common.hlsli"
#include "include/WaveSize.hlsli"

#include "raytracing/include/Payload.hlsli"
#include "raytracing/include/Geometry.hlsli"

#if defined(GROUP_TILING)
#   define DXC_STATIC_DISPATCH_GRID_DIM 1
#   include "include/ThreadGroupTilingX.hlsli"
#endif

// --------------------------------------------------------
// Copied from shaders\raytracing\include\Rays.hlsli
// --------------------------------------------------------

#ifndef RAY_FLAGS
#   define RAY_FLAGS (RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | RAY_FLAG_CULL_BACK_FACING_TRIANGLES)
#endif

#ifndef INSTANCE_MASK
#   define INSTANCE_MASK (0x7F) // InstanceMask::All, leaves the decal boxes out
#endif

Payload TraceRayOpaque(RaytracingAccelerationStructure scene, RayDesc ray, inout uint randomSeed)
{
    Payload payload;
    payload.Init(randomSeed);

#if USE_RAY_QUERY
    RayQuery<RAY_FLAGS | RAY_FLAG_FORCE_OPAQUE> rayQuery;
    rayQuery.TraceRayInline(scene, RAY_FLAG_NONE, INSTANCE_MASK, ray);

    while (rayQuery.Proceed())
    {
        if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            rayQuery.CommitNonOpaqueTriangleHit();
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
    TraceRay(Scene, RAY_FLAGS | RAY_FLAG_FORCE_OPAQUE, INSTANCE_MASK, DIFFUSE_RAY_HITGROUP_IDX, 0, DIFFUSE_RAY_MISS_IDX, ray, payload);
#endif
    
    randomSeed = payload.randomSeed;
    
    return payload;
}

// --------------------------------------------------------

#include "interop/Material/MaterialBaseData.hlsli"
#if defined(SKYRIM)
#   include "interop/Material/Skyrim/LightingMaterialData.hlsli"
#elif defined(FALLOUT4)
#   include "interop/Material/Fallout4/LightingMaterialData.hlsli"
#endif

#if USE_RAY_QUERY
WAVE_SIZE(32)
[numthreads(THREAD_GROUP_SIZE, THREAD_GROUP_SIZE, 1)]
#   if defined(GROUP_TILING)
void Main(uint2 GTid : SV_GroupThreadID, uint2 Gid : SV_GroupID)
#   else
void Main(uint2 idx : SV_DispatchThreadID)
#   endif
#else
[shader("raygeneration")]
void Main()
#endif
{
#if USE_RAY_QUERY
    uint2 size = Camera.RenderSize;  
#   if defined(GROUP_TILING)    
    uint2 idx = ThreadGroupTilingX((size + THREAD_GROUP_SIZE - 1) / THREAD_GROUP_SIZE, THREAD_GROUP_SIZE.xx, 32, GTid.xy, Gid.xy);
#   endif
    if (any(idx >= size))
        return;
#else    
    uint2 idx = DispatchRaysIndex().xy;
    uint2 size = DispatchRaysDimensions().xy;
#endif

    RayDesc sourceRay = SetupPrimaryRay(idx, size, Camera);
    
    const float3 sourceDirection = sourceRay.Direction;
    
    uint randomSeed = InitRandomSeed(idx, size, Camera.FrameIndex);

    Payload sourcePayload = TraceRayOpaque(Scene, sourceRay, randomSeed);

    if (!sourcePayload.Hit())
    {
        Output[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }
          
    float3 sourcePosition = Camera.Position.xyz + sourceDirection * sourcePayload.hitDistance;
    
    float3 color = float3(0, 0, 0);
    
    //bool2 pattern = frac(sourcePosition.xy * GAME_UNIT_TO_M) > 0.5;
    //color = (pattern.x ^ pattern.y ? 0.6 : 0.4).rrr;
    
    float3 uvw = GetBary(sourcePayload.Barycentrics());
    
    Instance sourceInstance;
    Transform sourceTransform;
    Mesh sourceMesh = GetMeshAndTransform(sourcePayload, sourceInstance, sourceTransform);
    uint sourceMeshSlot = sourceMesh.MeshID;
    Properties sourceProps = GetMeshProperties(sourceMeshSlot);
    
    Vertex v0;
    Vertex v1;
    Vertex v2;
    GetVertices(sourceMesh, sourceProps, sourcePayload.primitiveIndex, v0, v1, v2);

    float3x3 objectToWorld3x3 = mul((float3x3) sourceInstance.Transform, (float3x3) sourceTransform.Transform);
    
    float3 normalWS = normalize(mul(NormalTransformMatrix(objectToWorld3x3), Interpolate(v0.Normal, v1.Normal, v2.Normal, uvw)));
    //float3 tangentWS = normalize(mul(objectToWorld3x3, Interpolate(v0.Tangent, v1.Tangent, v2.Tangent, uvw)));
    //float3 bitangentWS = normalize(mul(objectToWorld3x3, Interpolate(v0.Bitangent, v1.Bitangent, v2.Bitangent, uvw)));
    
    color = normalWS * 0.5f + 0.5f;
    
    /*ByteAddressBuffer materials = Materials[0];
    uint typeFeature = materials.Load(sourceMesh.GetMaterialOffset());

    uint16_t type = (uint16_t) (typeFeature & 0xFFFF);
    uint16_t feature = (uint16_t) (typeFeature >> 16);
    
    if (type == Type::Lighting)
    {
        LightingMaterialData lightingMaterial = materials.Load<LightingMaterialData> (sourceMesh.GetMaterialOffset());
        float2 texCoord = lightingMaterial.TexCoord(Interpolate(v0.Texcoord0, v1.Texcoord0, v2.Texcoord0, uvw));
            
        const Texture2D diffuseTexture = Textures[lightingMaterial.DiffuseTexture];          
        color = diffuseTexture.SampleLevel(DefaultSampler, texCoord, 0).rgb;
    }*/
    
    Output[idx] = float4(color, 1.0f);
}
