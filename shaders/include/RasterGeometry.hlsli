#ifndef RASTER_GEOMETRY_HLSLI
#define RASTER_GEOMETRY_HLSLI

// Vertex pulling shared by the raster passes (GBufferRaster, the raster depth and deferred G-buffer passes).
// The including shader declares the scene resources first:
//   Instances, Meshes, Transforms, InstanceTransforms, PropertiesBuffer, MeshSlotRemap,
//   Indices[], Vertices[], PrevPositions[], DynamicPositions[]

#include "include/Common.hlsli"

#include "interop/Vertex.hlsli"
#include "interop/Triangle.hlsli"
#include "interop/Mesh.hlsli"
#include "interop/Properties.hlsli"
#include "interop/Instance.hlsli"
#include "interop/Transform.hlsli"

Triangle GetTriangle(in uint meshIndex, in uint indexByteOffset, in uint primitiveIdx)
{
    const uint byteAddr = indexByteOffset + primitiveIdx * 6u;
    const uint alignedAddr = byteAddr & ~3u;
    const uint d0 = Indices[NonUniformResourceIndex(meshIndex)].Load(alignedAddr);
    const uint d1 = Indices[NonUniformResourceIndex(meshIndex)].Load(alignedAddr + 4u);

    Triangle tri;
    if ((byteAddr & 2u) == 0)
    {
        tri.x = (uint16_t)(d0 & 0xFFFF);
        tri.y = (uint16_t)(d0 >> 16);
        tri.z = (uint16_t)(d1 & 0xFFFF);
    }
    else
    {
        tri.x = (uint16_t)(d0 >> 16);
        tri.y = (uint16_t)(d1 & 0xFFFF);
        tri.z = (uint16_t)(d1 >> 16);
    }
    return tri;
}

// Decodes a signed-normalized byte4 (ubyte4 * 2 - 1) from a raw uint.
inline float4 UnpackByte4SNorm(uint packed)
{
    const float4 v = float4(
        (float)((packed >>  0) & 0xFF),
        (float)((packed >>  8) & 0xFF),
        (float)((packed >> 16) & 0xFF),
        (float)((packed >> 24) & 0xFF));
    return v * (1.0f / 255.0f) * 2.0f - 1.0f;
}

Vertex GetVertex(ByteAddressBuffer vertices, VertexDesc vertexDesc, uint vertexByteOffset, uint index, bool isMSN, uint numVertices)
{
    Vertex vertex = (Vertex)0;

    const uint vertexSize = (uint)vertexDesc.GetVertexSize();
    
    // Cast to 32-bit before multiplying: GetVertexSize() and index are uint16_t, so a 16-bit
    // multiply would overflow (e.g. stride 32 * index 2048 = 0) and corrupt high-index vertices.
    const uint vertexOffset = vertexByteOffset + vertexSize * index;

    float4 pos = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float4 normal = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float4 bitangent = float4(0.0f, 0.0f, 0.0f, 0.0f);

    // Position (float4; w carries tangent.x)
    if (vertexDesc.HasFlag(VertexFlags::Vertex))
    {
        const uint offset = vertexOffset + vertexDesc.GetAttributeOffset(VertexAttribute::Position);
        if (vertexDesc.HasFlag(VertexFlags::FullPrec))
        {
            pos = asfloat(vertices.Load4(offset));
        }
        else
        {
            const uint2 packed = vertices.Load2(offset);
            pos.x = f16tof32(packed.x & 0xFFFF);
            pos.y = f16tof32(packed.x >> 16);
            pos.z = f16tof32(packed.y & 0xFFFF);
            pos.w = f16tof32(packed.y >> 16);
        }
        vertex.Position = pos.xyz;
    }

    // Texcoord0 (half2)
    if (vertexDesc.HasFlag(VertexFlags::UV))
    {
        const uint offset = vertexOffset + vertexDesc.GetAttributeOffset(VertexAttribute::Texcoord0);
        const uint packed = vertices.Load(offset);
        vertex.Texcoord0 = half2(f16tof32(packed & 0xFFFF), f16tof32(packed >> 16));
    }

    // Normal (byte4 snorm; w carries tangent.y)
    if (vertexDesc.HasFlag(VertexFlags::Normal))
    {
        const uint offset = vertexOffset + vertexDesc.GetAttributeOffset(VertexAttribute::Normal);
        normal = UnpackByte4SNorm(vertices.Load(offset));

        const float3 N = normalize(normal.xyz);
        vertex.Normal = (half3)N;

        // Tangent (reconstructed from the binormal attribute; w carries tangent.z)
        if (vertexDesc.HasFlag(VertexFlags::Tangent))
        {
            const uint tangOffset = vertexOffset + vertexDesc.GetAttributeOffset(VertexAttribute::Binormal);
            bitangent = UnpackByte4SNorm(vertices.Load(tangOffset));

            float3 B = bitangent.xyz;
            B = normalize(B - N * dot(N, B));
            vertex.Bitangent = (half3)B;
            
            float3 T = float3(pos.w, normal.w, bitangent.w);
            T = normalize(T - N * dot(N, T));
            vertex.Tangent = (half3)T;
        }
    }

    // Vertex color
    if (vertexDesc.HasFlag(VertexFlags::Colors))
    {
        const uint offset = vertexOffset + vertexDesc.GetAttributeOffset(VertexAttribute::Color);
        const uint packed = vertices.Load(offset);
        vertex.Color.x = (packed >> 0) & 0xFF;
        vertex.Color.y = (packed >> 8) & 0xFF;
        vertex.Color.z = (packed >> 16) & 0xFF;
        vertex.Color.w = (packed >> 24) & 0xFF;
    }

    // Landscape blend data (two packed uints)
    if (vertexDesc.HasFlag(VertexFlags::LandData))
    {
        const uint offset = vertexOffset + vertexDesc.GetAttributeOffset(VertexAttribute::LandData);
        const uint packed0 = vertices.Load(offset);
        const uint packed1 = vertices.Load(offset + 4);

        vertex.LandBlend0.x = (packed0 >> 0) & 0xFF;
        vertex.LandBlend0.y = (packed0 >> 8) & 0xFF;
        vertex.LandBlend0.z = (packed0 >> 16) & 0xFF;
        vertex.LandBlend0.w = (packed0 >> 24) & 0xFF;

        vertex.LandBlend1.x = (packed1 >> 0) & 0xFF;
        vertex.LandBlend1.y = (packed1 >> 8) & 0xFF;
        vertex.LandBlend1.z = (packed1 >> 16) & 0xFF;
        vertex.LandBlend1.w = (packed1 >> 24) & 0xFF;
    }

    if (isMSN)
    {
        const uint quatOffset = vertexByteOffset + (vertexSize * numVertices) + index * 8u;
        const uint2 packed = vertices.Load2(quatOffset);
        
        half4 q;
        q.x = (half)f16tof32(packed.x & 0xffff);
        q.y = (half)f16tof32(packed.x >> 16);
        q.z = (half)f16tof32(packed.y & 0xffff);
        q.w = (half)f16tof32(packed.y >> 16);
        
        vertex.Normal = q.xyz;
        vertex.Tangent.x = q.w;
    }
    
    return vertex;
}

Vertex GetVertex(ByteAddressBuffer vertices, VertexDesc vertexDesc, uint index, bool isMSN, uint numVertices)
{
    return GetVertex(vertices, vertexDesc, 0u, index, isMSN, numVertices);
}

struct RasterVertex
{
    uint GeometrySlot;
    uint MeshSlot;
    Mesh Mesh;
    Properties Props;

    // Mesh-local attributes, Position holds the live (skinned, animated or wind swayed) position
    Vertex Vertex;

    // Relative to CameraData::Position (PositionPrev for the previous one). Clip positions start from these: the
    // camera is taken off the object's translation once, so far from the world origin the float rounding is one
    // shift of the whole object rather than per vertex noise (thin geometry z-fights otherwise).
    float3 RelativePosition;
    float3 PrevRelativePosition;

    // Absolute, for shading
    float3 WorldPosition;
    float3 PrevWorldPosition;
    float3x3 ObjectToWorld;
};

// Rotation part, then the translation relative to `origin`, of instance * mesh applied to a mesh-local position
float3 RelativeTransform(float3x4 instanceTransform, float3x4 meshTransform, float3 position, float3 origin)
{
    const float3x3 rotation = mul((float3x3) instanceTransform, (float3x3) meshTransform);
    const float3 meshTranslation = float3(meshTransform[0].w, meshTransform[1].w, meshTransform[2].w);
    const float3 instanceTranslation = float3(instanceTransform[0].w, instanceTransform[1].w, instanceTransform[2].w);
    const float3 translation = mul((float3x3) instanceTransform, meshTranslation) + instanceTranslation;

    // precise: the depth prepass and the G-buffer pass (depth EQUAL) must agree bit for bit
    precise float3 relative = mul(rotation, position) + (translation - origin);
    return relative;
}

// One vertex of draw record `drawIndex` (a MeshSlotRemap entry).
// Non-indexed: vertexID = triangle * 3 + corner, the index is pulled here.
// RASTER_INDEXED: drawn from the mesh's index pool with base vertex 0, vertexID is the mesh-local vertex index.
RasterVertex FetchRasterVertex(uint drawIndex, uint vertexID, uint instanceID)
{
    RasterVertex o;

    const uint packed = MeshSlotRemap.Load(drawIndex * 4u);
    const uint geometrySlot = packed & 0xFFFFu;
    const uint instanceIndex = packed >> 16;

    Instance instance = Instances[NonUniformResourceIndex(instanceIndex)];

    Mesh mesh = Meshes[NonUniformResourceIndex(geometrySlot)];
    const uint meshSlot = mesh.MeshID;
    Transform meshTransform;
    if (mesh.Type == MeshType::MergedInstance)
        meshTransform = InstanceTransforms[NonUniformResourceIndex(mesh.InstanceTransformBase + instanceID)];
    else
        meshTransform = Transforms[NonUniformResourceIndex(meshSlot)];

    Properties props = PropertiesBuffer.Load<Properties>(meshSlot * sizeof(Properties));

#if defined(RASTER_INDEXED)
    const uint16_t triVertex = (uint16_t)vertexID;
#else
    const uint triangleID = vertexID / 3;
    const uint vertexInTriangle = vertexID % 3;

    const uint safePrimitiveIndex = min(triangleID, (uint)max(0, (int)mesh.NumTriangles - 1));
    Triangle tri = GetTriangle(mesh.IndexID, mesh.IndexOffset, safePrimitiveIndex);
    const uint16_t triVerts[3] = { tri.x, tri.y, tri.z };
    uint16_t triVertex = triVerts[vertexInTriangle];
#endif

    const bool isMSN = (props.ShaderFlags & ShaderFlags::kModelSpaceNormals) != 0;
    ByteAddressBuffer vertices = Vertices[NonUniformResourceIndex(mesh.VertexID)];
    Vertex vertex = GetVertex(vertices, mesh.VertexDesc, mesh.VertexOffset, triVertex, isMSN, mesh.NumVertices);

    // Position-less dynamic meshes (BSDynamicTriShape) keep positions in a live float4 buffer.
    StructuredBuffer<float4> dynPos = DynamicPositions[NonUniformResourceIndex(mesh.DynamicID)];
    if (mesh.HasFloatPositions())
    {
        vertex.Position = dynPos[NonUniformResourceIndex(triVertex)].xyz;
    }

    // Previous-frame vertex position (mesh-local space) for motion vectors.
    // Mirrors Geometry.hlsli: skinned meshes and position-full dynamics read the prev-position
    // buffer (written by the skinning / vertex animation passes); position-less dynamics keep the previous set
    // immediately after the current one; static meshes reuse the current position (PrevTransforms
    // capture object motion).
    float3 prevVertexPosition = vertex.Position;
    if (mesh.HasWindPositions())
    {
        // Merged grass with wind: swayed per-instance positions, [current N*V | previous N*V].
        const uint windIndex = instanceID * mesh.NumVertices + triVertex;
        vertex.Position = dynPos[windIndex].xyz;
        prevVertexPosition = dynPos[windIndex + mesh.InstanceCount * mesh.NumVertices].xyz;
    }
    else if (mesh.HasFloatPositions())
        prevVertexPosition = dynPos[NonUniformResourceIndex(triVertex + mesh.NumVertices)].xyz;
    else if (mesh.HasPrevPositions())
        prevVertexPosition = PrevPositions[NonUniformResourceIndex(mesh.VertexID)][triVertex];

    o.GeometrySlot = geometrySlot;
    o.MeshSlot = meshSlot;
    o.Mesh = mesh;
    o.Props = props;
    o.Vertex = vertex;
    o.RelativePosition = RelativeTransform(instance.Transform, meshTransform.Transform, vertex.Position, Camera.Position);
    o.PrevRelativePosition = RelativeTransform(instance.PrevTransform, meshTransform.PrevTransform, prevVertexPosition, Camera.PositionPrev);
    o.WorldPosition = o.RelativePosition + Camera.Position;
    o.PrevWorldPosition = o.PrevRelativePosition + Camera.PositionPrev;
    o.ObjectToWorld = mul((float3x3) instance.Transform, (float3x3) meshTransform.Transform);

    return o;
}

struct RasterAttributes
{
    float3 Normal;
    float3 Tangent;
    float3 Bitangent;
    float4 Color;
    float4 LandBlend0;
    float4 LandBlend1;
};

// World space tangent frame, vertex color and landscape blend weights, with the defaults of absent attributes
RasterAttributes GetRasterAttributes(RasterVertex rv)
{
    RasterAttributes o;

    const VertexDesc vertexDesc = rv.Mesh.VertexDesc;
    if (vertexDesc.HasFlag(VertexFlags::Normal))
    {
        o.Normal = normalize(mul(NormalTransformMatrix(rv.ObjectToWorld), rv.Vertex.Normal));
        o.Tangent = normalize(mul(rv.ObjectToWorld, rv.Vertex.Tangent));
        o.Bitangent = normalize(mul(rv.ObjectToWorld, rv.Vertex.Bitangent));
    }
    else
    {
        o.Normal = float3(0.0f, 0.0f, 1.0f);
        o.Tangent = float3(0.0f, 1.0f, 0.0f);
        o.Bitangent = float3(1.0f, 0.0f, 0.0f);
    }

    if (vertexDesc.HasFlag(VertexFlags::Colors))
        o.Color = rv.Vertex.Color.unpack();
    else
        o.Color = float4(1.0f, 1.0f, 1.0f, 1.0f);

    if (vertexDesc.HasFlag(VertexFlags::LandData))
    {
        o.LandBlend0 = rv.Vertex.LandBlend0.unpack();
        o.LandBlend1 = rv.Vertex.LandBlend1.unpack();
    }
    else
    {
        o.LandBlend0 = float4(0.0f, 0.0f, 0.0f, 0.0f);
        o.LandBlend1 = float4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    return o;
}

#endif // RASTER_GEOMETRY_HLSLI
