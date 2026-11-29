#include "Interop/Vertex.hlsli"
#include "Interop/LandLODUpdate.hlsli"
#include "include/WaveSize.hlsli"
#include "include/Vulkan.hlsli"

struct PushContants
{
    float4 HighDetailRange;
};

VK_PUSH_CONSTANT ConstantBuffer<PushContants> PC : register(b0);

StructuredBuffer<LandLODUpdate> UpdateData  : register(t0);

VK_BINDING(1, 0) ByteAddressBuffer   Vertices[]       : register(t0, space2);
VK_BINDING(2, 0) RWByteAddressBuffer OutputVertices[] : register(u0);

float3 AdjustLodLandscapeVertexPositionMS(float3 positionMS, float3 positionWS, float4 cellParams)
{
    float worldXShift = positionWS.x - cellParams.x;
    float worldYShift = positionWS.y - cellParams.y;
    if ((abs(worldXShift) < cellParams.z) && (abs(worldYShift) < cellParams.w))
    {
        positionMS.z -= (230 + positionWS.z / 1e9);
    }
    return positionMS;
}

WAVE_SIZE(32)
[numthreads(1, 32, 1)]
void Main(uint2 DTid : SV_DispatchThreadID)
{
    const uint meshIndex = DTid.x;
    const uint vertexIndex = DTid.y;

    LandLODUpdate updateData = UpdateData[meshIndex];

    if (vertexIndex >= updateData.VertexCount)
        return;

    uint shapeIndex = NonUniformResourceIndex(updateData.Index);
    uint addr = vertexIndex * updateData.VertexStride;

    // Position is the first attribute: float3, or half4 (w carries other data and is preserved).
    const bool fullPrecision = (updateData.Flags & LandLODUpdateFlags::FullPrecision) != 0;

    float3 positionMS;
    uint2 packed = uint2(0, 0);
    if (fullPrecision)
    {
        positionMS = asfloat(Vertices[shapeIndex].Load3(addr));
    }
    else
    {
        packed = Vertices[shapeIndex].Load2(addr);
        positionMS = float3(f16tof32(packed.x & 0xFFFF), f16tof32(packed.x >> 16), f16tof32(packed.y & 0xFFFF));
    }

    float3 positionWS = mul(updateData.Transform, float4(positionMS, 1.0));

    positionMS = AdjustLodLandscapeVertexPositionMS(positionMS, positionWS, PC.HighDetailRange);

    if (fullPrecision)
    {
        OutputVertices[shapeIndex].Store3(addr, asuint(positionMS));
    }
    else
    {
        // Only z changes; x, y and w keep their original bits.
        packed.y = (packed.y & 0xFFFF0000) | (f32tof16(positionMS.z) & 0xFFFF);
        OutputVertices[shapeIndex].Store2(addr, packed);
    }
}