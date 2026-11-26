#ifndef GEOMETRY_HLSL
#define GEOMETRY_HLSL

#include "raytracing/include/Payload.hlsli"
#include "raytracing/include/SIA.hlsli"

#include "interop/Mesh.hlsli"
#include "interop/Instance.hlsli"
#include "interop/Transform.hlsli"
#include "interop/Properties.hlsli"
#include "interop/Vertex.hlsli"

float3 GetBary(float2 barycentrics)
{
    return float3(
        1.0f - barycentrics.x - barycentrics.y,
        barycentrics.x,
        barycentrics.y
    );
}

inline float Interpolate(float u, float v, float w, float3 uvw)
{
    return u * uvw.x + v * uvw.y + w * uvw.z;
}

inline float Interpolate(half u, half v, half w, float3 uvw)
{
    return u * uvw.x + v * uvw.y + w * uvw.z;
}

inline float2 Interpolate(half2 u, half2 v, half2 w, float3 uvw)
{
    return u * uvw.x + v * uvw.y + w * uvw.z;
}

inline float3 Interpolate(float3 u, float3 v, float3 w, float3 uvw)
{
    return u * uvw.x + v * uvw.y + w * uvw.z;
}

inline float3 Interpolate(half3 u, half3 v, half3 w, float3 uvw)
{
    return u * uvw.x + v * uvw.y + w * uvw.z;
}

inline float4 Interpolate(half4 u, half4 v, half4 w, float3 uvw)
{
    return u * uvw.x + v * uvw.y + w * uvw.z;
}

inline float4 InterpolateQuaternion(half4 u, half4 v, half4 w, float3 bary)
{
    float4 q0 = (float4)u;
    float4 q1 = (float4)v;
    float4 q2 = (float4)w;

    // hemisphere alignment
    if (dot(q0, q1) < 0.0) q1 = -q1;
    if (dot(q0, q2) < 0.0) q2 = -q2;

    float4 q =
        q0 * bary.x +
        q1 * bary.y +
        q2 * bary.z;

    return normalize(q);
}

Instance GetInstance(uint instanceIdx)
{
    const uint safeInstanceIndex = min(instanceIdx, Raytracing.NumInstances);
    return Instances[NonUniformResourceIndex(safeInstanceIndex)];
}

uint GetSafeMeshIndex(in Instance instance, uint geometryIndex)
{
    // Merged-instance clusters have NumGeometry == 1, so safeGeometryIndex clamps to 0 for all geometryIndex values.
    const uint safeGeometryIndex = (instance.NumGeometry > 1u) ? min(geometryIndex, instance.NumGeometry - 1u) : 0u;
    return min(instance.FirstGeometryID + safeGeometryIndex, Raytracing.NumMeshes);
}

// Reads the geometry slot from the indirection buffer: entry.x = geometrySlot, entry.y = instanceID
// Meshes[geometrySlot] has the per-geometry MeshData, access .MeshID for transforms/properties.
uint GetMeshSlotFromRemap(in Instance instance, uint geometryIndex)
{
    return MeshSlotRemap.Load(GetSafeMeshIndex(instance, geometryIndex) * 4) & 0xFFFF;
}

// Merged-instance (grass) BLASes are a single geometry spanning every instance: split the hit primitive into the
// instance (returned, the per-instance geometry index everything else expects) and its triangle in the blade mesh.
uint ResolveMergedInstance(in Mesh mesh, inout uint primitiveIndex)
{
    const uint trianglesPerInstance = max((uint)mesh.NumTriangles, 1u);
    const uint instanceIndex = primitiveIndex / trianglesPerInstance;
    primitiveIndex -= instanceIndex * trianglesPerInstance;
    return instanceIndex;
}

// Resolves both the mesh and the per-hit transform. Merged-instance meshes pull the transform from the
// instance transform pool; everything else reads the composed transform buffer.
Mesh GetMeshAndTransform(in Instance instance, uint geometryIndex, out Transform meshTransform)
{
    const uint geometrySlot = GetMeshSlotFromRemap(instance, geometryIndex);
    const Mesh mesh = Meshes[NonUniformResourceIndex(geometrySlot)];

    if (mesh.Type == MeshType::MergedInstance)
        meshTransform = InstanceTransforms[NonUniformResourceIndex(mesh.InstanceTransformBase + geometryIndex)];
    else
        meshTransform = Transforms[NonUniformResourceIndex(mesh.MeshID)];

    return mesh;
}

Transform GetMeshTransform(in Mesh mesh, uint geometryIndex)
{
    if (mesh.Type == MeshType::MergedInstance)
        return InstanceTransforms[NonUniformResourceIndex(mesh.InstanceTransformBase + geometryIndex)];

    return Transforms[NonUniformResourceIndex(mesh.MeshID)];
}

// Also rewrites a merged-instance hit in place (geometry index = instance, primitive index = blade triangle).
Mesh GetMeshAndTransform(inout Payload payload, out Instance instance, out Transform meshTransform)
{
    instance = GetInstance(payload.GetInstanceIndex());
    const Mesh mesh = Meshes[NonUniformResourceIndex(GetMeshSlotFromRemap(instance, payload.GetGeometryIndex()))];

    if (mesh.Type == MeshType::MergedInstance)
    {
        const uint instanceIndex = ResolveMergedInstance(mesh, payload.primitiveIndex);
        payload.PackInstanceGeometryIndex(payload.GetInstanceIndex(), instanceIndex);
        meshTransform = InstanceTransforms[NonUniformResourceIndex(mesh.InstanceTransformBase + instanceIndex)];
    }
    else
    {
        meshTransform = Transforms[NonUniformResourceIndex(mesh.MeshID)];
    }

    return mesh;
}

Mesh GetMeshAndTransform(in uint instanceIndex, uint geometryIndex, out Instance instance, out Transform meshTransform)
{
    instance = GetInstance(instanceIndex);
    return GetMeshAndTransform(instance, geometryIndex, meshTransform);
}

uint GetMeshSlot(in Instance instance, uint geometryIndex)
{
    return Meshes[NonUniformResourceIndex(GetMeshSlotFromRemap(instance, geometryIndex))].MeshID;
}

Properties GetMeshProperties(uint meshSlot)
{
    return PropertiesBuffer.Load<Properties>(meshSlot * sizeof(Properties));
}

Mesh GetMesh(in uint instanceIndex, in uint geometryIndex)
{
    Instance instance = GetInstance(instanceIndex);
    return Meshes[NonUniformResourceIndex(GetMeshSlotFromRemap(instance, geometryIndex))];
}

Mesh GetMesh(in uint instanceIndex, in uint geometryIndex, out Instance instance)
{
    instance = GetInstance(instanceIndex);
    return Meshes[NonUniformResourceIndex(GetMeshSlotFromRemap(instance, geometryIndex))];
}

Mesh GetMesh(in Payload payload, out Instance instance)
{
    instance = GetInstance(payload.GetInstanceIndex());
    return Meshes[NonUniformResourceIndex(GetMeshSlotFromRemap(instance, payload.GetGeometryIndex()))];
}

Mesh GetMesh(in Instance instance, in uint geometryIndex, out uint meshSlot)
{
    const uint slot = GetMeshSlotFromRemap(instance, geometryIndex);
    Mesh mesh = Meshes[NonUniformResourceIndex(slot)];
    meshSlot = mesh.MeshID;
    return mesh;
}

Mesh GetMesh(in uint instanceIndex, in uint geometryIndex, out Instance instance, out uint meshSlot)
{
    instance = GetInstance(instanceIndex);
    return GetMesh(instance, geometryIndex, meshSlot);
}

Mesh GetMesh(in Payload payload, out Instance instance, out uint meshSlot)
{
    instance = GetInstance(payload.GetInstanceIndex());
    return GetMesh(instance, payload.GetGeometryIndex(), meshSlot);
}

Properties GetMeshProperties(in Payload payload)
{
    Instance instance = GetInstance(payload.GetInstanceIndex());
    return GetMeshProperties(Meshes[NonUniformResourceIndex(GetMeshSlotFromRemap(instance, payload.GetGeometryIndex()))].MeshID);
}

uint GetMeshSlot(in Payload payload)
{
    Instance instance = GetInstance(payload.GetInstanceIndex());
    return Meshes[NonUniformResourceIndex(GetMeshSlotFromRemap(instance, payload.GetGeometryIndex()))].MeshID;
}

Transform GetTransform(in uint meshIndex)
{
    return Transforms[NonUniformResourceIndex(meshIndex)];
}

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

Triangle GetTriangle(in Mesh mesh, in uint primitiveIndex)
{
    const uint safePrimitiveIndex = min(primitiveIndex, (uint)max(0, (int)mesh.NumTriangles - 1));
    return GetTriangle(mesh.IndexID, mesh.IndexOffset, safePrimitiveIndex);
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

void GetVertices(in Mesh mesh, in Properties meshProps, in Triangle geomTriangle, out Vertex v0, out Vertex v1, out Vertex v2)
{
    const bool isMSN = (meshProps.ShaderFlags & ShaderFlags::kModelSpaceNormals) != 0;
    
    const ByteAddressBuffer vertices = Vertices[NonUniformResourceIndex(mesh.VertexID)];
    v0 = GetVertex(vertices, mesh.VertexDesc, mesh.VertexOffset, geomTriangle.x, isMSN, mesh.NumVertices);
    v1 = GetVertex(vertices, mesh.VertexDesc, mesh.VertexOffset, geomTriangle.y, isMSN, mesh.NumVertices);
    v2 = GetVertex(vertices, mesh.VertexDesc, mesh.VertexOffset, geomTriangle.z, isMSN, mesh.NumVertices);

    // Position-less dynamic meshes (BSDynamicTriShape) keep positions in the live float4 buffer,
    // not in the byte-address vertex buffer. Reconstruct them so flat normals / object-space pos are valid.
    if (mesh.Type == MeshType::Dynamic && !mesh.VertexDesc.HasFlag(VertexFlags::Vertex))
    {
        StructuredBuffer<float4> dynPos = DynamicPositions[NonUniformResourceIndex(mesh.DynamicID)];
        v0.Position = dynPos[geomTriangle.x].xyz;
        v1.Position = dynPos[geomTriangle.y].xyz;
        v2.Position = dynPos[geomTriangle.z].xyz;
    }
}

void GetVertices(in Mesh mesh, in Properties meshProps, in uint primitiveIndex, out Vertex v0, out Vertex v1, out Vertex v2)
{
    GetVertices(mesh, meshProps, GetTriangle(mesh, primitiveIndex), v0, v1, v2);
}

#if defined(HAS_PREV_POSITIONS)
void GetVertices(in Mesh mesh, in Properties meshProps, in uint primitiveIndex, out Vertex v0, out Vertex v1, out Vertex v2, out float3 prevPos0, out float3 prevPos1, out float3 prevPos2)
{
    const uint safePrimitiveIndex = min(primitiveIndex, (uint)max(0, (int)mesh.NumTriangles - 1));

    Triangle geomTriangle = GetTriangle(mesh.IndexID, mesh.IndexOffset, safePrimitiveIndex);

    const bool isMSN = (meshProps.ShaderFlags & ShaderFlags::kModelSpaceNormals) != 0;

    ByteAddressBuffer vertices = Vertices[NonUniformResourceIndex(mesh.VertexID)];
    v0 = GetVertex(vertices, mesh.VertexDesc, mesh.VertexOffset, geomTriangle.x, isMSN, mesh.NumVertices);
    v1 = GetVertex(vertices, mesh.VertexDesc, mesh.VertexOffset, geomTriangle.y, isMSN, mesh.NumVertices);
    v2 = GetVertex(vertices, mesh.VertexDesc, mesh.VertexOffset, geomTriangle.z, isMSN, mesh.NumVertices);

    if (mesh.Type == MeshType::Dynamic && !mesh.VertexDesc.HasFlag(VertexFlags::Vertex))
    {
        StructuredBuffer<float4> dynPos = DynamicPositions[NonUniformResourceIndex(mesh.DynamicID)];
        v0.Position = dynPos[geomTriangle.x].xyz;
        v1.Position = dynPos[geomTriangle.y].xyz;
        v2.Position = dynPos[geomTriangle.z].xyz;

        // Previous-frame positions are stored immediately after the current ones.
        const uint prevBase = mesh.NumVertices;
        prevPos0 = dynPos[prevBase + geomTriangle.x].xyz;
        prevPos1 = dynPos[prevBase + geomTriangle.y].xyz;
        prevPos2 = dynPos[prevBase + geomTriangle.z].xyz;
    }
    else
    {
        StructuredBuffer<float3> prevVertices = PrevPositions[NonUniformResourceIndex(mesh.VertexID)];
        prevPos0 = prevVertices[geomTriangle.x];
        prevPos1 = prevVertices[geomTriangle.y];
        prevPos2 = prevVertices[geomTriangle.z];
    }
}
#endif

// Merged grass with wind: per-instance swayed positions live in the dynamic position buffer,
// [current N*V | previous N*V], indexed by instance (geometry index) * V + vertex.
void GetWindPositions(in Mesh mesh, uint geometryIndex, in Triangle tri, out float3 p0, out float3 p1, out float3 p2)
{
    StructuredBuffer<float4> windPositions = DynamicPositions[NonUniformResourceIndex(mesh.DynamicID)];
    const uint base = geometryIndex * mesh.NumVertices;
    p0 = windPositions[base + tri.x].xyz;
    p1 = windPositions[base + tri.y].xyz;
    p2 = windPositions[base + tri.z].xyz;
}

void GetPrevWindPositions(in Mesh mesh, uint geometryIndex, in Triangle tri, out float3 p0, out float3 p1, out float3 p2)
{
    StructuredBuffer<float4> windPositions = DynamicPositions[NonUniformResourceIndex(mesh.DynamicID)];
    const uint base = (mesh.InstanceCount + geometryIndex) * mesh.NumVertices;
    p0 = windPositions[base + tri.x].xyz;
    p1 = windPositions[base + tri.y].xyz;
    p2 = windPositions[base + tri.z].xyz;
}

half2 GetVertexTexcoord0(in ByteAddressBuffer vertices, in VertexDesc vertexDesc, uint vertexByteOffset, uint index)
{
    if (vertexDesc.HasFlag(VertexFlags::UV))
    {
        // Cast to 32-bit before multiplying: GetVertexSize() and index are uint16_t,
        // a 16-bit multiply would overflow and corrupt high-index vertices.
        const uint vertexOffset = vertexByteOffset + (uint)vertexDesc.GetVertexSize() * index;
        const uint offset = vertexOffset + vertexDesc.GetAttributeOffset(VertexAttribute::Texcoord0);
        const uint packed = vertices.Load(offset);
        return half2(f16tof32(packed & 0xFFFF), f16tof32(packed >> 16));
    }

    return (half2)0;
}

half GetVertexColorAlpha(in ByteAddressBuffer vertices, in VertexDesc vertexDesc, uint vertexByteOffset, uint index)
{
    if (vertexDesc.HasFlag(VertexFlags::Colors))
    {
        const uint vertexOffset = vertexByteOffset + (uint)vertexDesc.GetVertexSize() * index;
        const uint offset = vertexOffset + vertexDesc.GetAttributeOffset(VertexAttribute::Color);
        const uint packed = vertices.Load(offset);
        return half(((packed >> 24) & 0xFF) * BYTE_NORM_RCP);
    }

    return (half)1;
}

void GetTriangleTexcoords(
    in Mesh mesh, in Triangle geomTriangle, in bool wantColorAlpha,
    out half2 texcoord0, out half2 texcoord1, out half2 texcoord2,
    out half alpha0, out half alpha1, out half alpha2)
{
    const ByteAddressBuffer vertices = Vertices[NonUniformResourceIndex(mesh.VertexID)];
    texcoord0 = GetVertexTexcoord0(vertices, mesh.VertexDesc, mesh.VertexOffset, geomTriangle.x);
    texcoord1 = GetVertexTexcoord0(vertices, mesh.VertexDesc, mesh.VertexOffset, geomTriangle.y);
    texcoord2 = GetVertexTexcoord0(vertices, mesh.VertexDesc, mesh.VertexOffset, geomTriangle.z);

    if (wantColorAlpha)
    {
        alpha0 = GetVertexColorAlpha(vertices, mesh.VertexDesc, mesh.VertexOffset, geomTriangle.x);
        alpha1 = GetVertexColorAlpha(vertices, mesh.VertexDesc, mesh.VertexOffset, geomTriangle.y);
        alpha2 = GetVertexColorAlpha(vertices, mesh.VertexDesc, mesh.VertexOffset, geomTriangle.z);
    }
    else
    {
        alpha0 = (half)0;
        alpha1 = (half)0;
        alpha2 = (half)0;
    }
}

void GetTriangleTexcoords(
    in Mesh mesh, in uint primitiveIndex, in bool wantColorAlpha,
    out half2 texcoord0, out half2 texcoord1, out half2 texcoord2,
    out half alpha0, out half alpha1, out half alpha2)
{
    GetTriangleTexcoords(mesh, GetTriangle(mesh, primitiveIndex), wantColorAlpha,
        texcoord0, texcoord1, texcoord2, alpha0, alpha1, alpha2);
}

#endif // GEOMETRY_HLSL
