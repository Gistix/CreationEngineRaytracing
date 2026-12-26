// Raster culling: one thread per (draw record, view).
// Appends the visible draws of each view to the list of their class and index pool (RasterCullConstants::Lists) and
// counts them in DrawCounts, drawn with drawIndirectCount. Draws whose indices sit in an index pool go to IndexedArgs,
// drawn with drawIndexedIndirectCount.
//
// Phase 0, every view: frustum test, plus for the main view a HiZ test against last frame's pyramid
// (reprojected with last frame's camera). Draws rejected only by the HiZ set their bit in OccludedBits.
// Phase 1, main view only: draws with their bit set are retested against this frame's pyramid, built from the
// phase 0 depth, and the survivors go to the recovery records. Nothing visible is lost: phase 1 tests against a
// subset of this frame's occluders.

#include "interop/CameraData.hlsli"
#include "interop/RasterView.hlsli"
#include "interop/Mesh.hlsli"
#include "interop/Properties.hlsli"
#include "interop/Instance.hlsli"
#include "interop/Transform.hlsli"
#include "interop/Material/MaterialBaseData.hlsli"
#include "include/WaveSize.hlsli"
#include "include/Vulkan.hlsli"

ConstantBuffer<CameraData>          Camera          : register(b0);
ConstantBuffer<RasterCullConstants> Cull            : register(b1);

ByteAddressBuffer                   MeshSlotRemap   : register(t0);
StructuredBuffer<Mesh>              Meshes          : register(t1);
ByteAddressBuffer                   PropertiesBuffer : register(t2);
StructuredBuffer<float4>            InstanceBounds  : register(t3);
StructuredBuffer<RasterView>        Views           : register(t4);
Texture2D<float>                    HiZ             : register(t5);
ByteAddressBuffer                   MaterialBuffer  : register(t6);
ByteAddressBuffer                   IndexPoolTable  : register(t7);
StructuredBuffer<Instance>          Instances       : register(t8);
StructuredBuffer<Transform>         Transforms      : register(t9);
StructuredBuffer<float4>            MeshBounds      : register(t10);

RWStructuredBuffer<DrawIndirectCommand> Args        : register(u0);
RWByteAddressBuffer                 OccludedBits    : register(u1);
RWByteAddressBuffer                 DrawCounts      : register(u2);
RWStructuredBuffer<DrawIndexedIndirectCommand> IndexedArgs : register(u3);

// Draw class, or ~0u when the raster doesn't own the draw (it stays with the game)
// Must agree with Util::Culling::ShouldCullForRaster, which removes the same geometry from the game's passes, and
// IndexPools::Update, which sizes the lists.
uint Classify(Mesh mesh, Properties props)
{
    const MaterialBaseData material = MaterialBuffer.Load<MaterialBaseData>(mesh.GetMaterialOffset());

    // TODO: grass, distant trees and the other material types once their raster materials exist
    if (material.Type != Type::Lighting)
        return ~0u;

    // Forward passes: blended (CERT maps most blending to Transmission), additive and refractive geometry,
    // eyes and Pip-Boy/terminal screens
    if ((props.AlphaFlags & (AlphaFlags::Blend | AlphaFlags::Transmission | AlphaFlags::Additive)) != 0)
        return ~0u;
    if ((props.ShaderFlags & (ShaderFlags::kRefraction | ShaderFlags::kMenuScreen)) != 0)
        return ~0u;
    if (material.Feature == Feature::kEye)
        return ~0u;

    const bool twoSided = (props.ShaderFlags & ShaderFlags::kTwoSided) != 0;

    if ((props.AlphaFlags & AlphaFlags::Test) != 0)
        return twoSided ? RasterDrawClass::AlphaTestTwoSided : RasterDrawClass::AlphaTest;

    return twoSided ? RasterDrawClass::TwoSided : RasterDrawClass::Opaque;
}

// World space bounding sphere: the mesh's own where it has one, the whole instance's (cluster) otherwise
float4 GetBound(uint geometrySlot, uint instanceIndex, Mesh mesh)
{
    const float4 instanceBound = InstanceBounds[instanceIndex];
    const float4 meshBound = MeshBounds[geometrySlot];
    if (meshBound.w <= 0.0f)
        return instanceBound;

    const float3x4 instanceTransform = Instances[instanceIndex].Transform;
    const float3x4 meshTransform = Transforms[mesh.MeshID].Transform;

    const float3 center = mul(instanceTransform, float4(mul(meshTransform, float4(meshBound.xyz, 1.0f)), 1.0f));
    const float3x3 rotation = mul((float3x3)instanceTransform, (float3x3)meshTransform);
    const float scale = sqrt(max(dot(rotation[0], rotation[0]), max(dot(rotation[1], rotation[1]), dot(rotation[2], rotation[2]))));

    // A little slack for the rounding far from the world origin
    const float radius = meshBound.w * scale * 1.01f + 1.0f;
    return radius < instanceBound.w ? float4(center, radius) : instanceBound;
}

bool FrustumTest(RasterView view, float3 center, float radius)
{
    [unroll]
    for (uint i = 0; i < 6; i++)
    {
        if (dot(view.FrustumPlanes[i].xyz, center) + view.FrustumPlanes[i].w < -radius)
            return false;
    }
    return true;
}

// False when no shadow of the sphere can reach the view's receivers: the sphere lies outside a receiver plane and the
// light carries its shadow further out (or along the plane). The sweep is unbounded, so nothing that lands is lost.
bool ReceiverTest(RasterView view, float3 center, float radius)
{
    [unroll]
    for (uint i = 0; i < 6; i++)
    {
        const float4 plane = view.ReceiverPlanes[i];
        if (dot(plane.xyz, center) + plane.w < -radius && dot(plane.xyz, view.LightDirection.xyz) <= 0.0f)
            return false;
    }
    return true;
}

// True when the sphere's screen bounds lie entirely behind the pyramid. Standard depth: larger is farther,
// so the pyramid keeps the farthest depth of each texel footprint.
bool HiZOccluded(float4x4 viewProj, float3 center, float radius)
{
    float2 minUV = 1.0f;
    float2 maxUV = 0.0f;
    float nearestDepth = 1.0f;

    [unroll]
    for (uint corner = 0; corner < 8; corner++)
    {
        const float3 offset = float3((corner & 1) ? radius : -radius, (corner & 2) ? radius : -radius, (corner & 4) ? radius : -radius);
        const float4 clip = mul(viewProj, float4(center + offset, 1.0f));

        // Crosses the near plane: keep it
        if (clip.w <= 1e-4f)
            return false;

        const float3 ndc = clip.xyz / clip.w;
        const float2 uv = ndc.xy * float2(0.5f, -0.5f) + 0.5f;

        minUV = min(minUV, uv);
        maxUV = max(maxUV, uv);
        nearestDepth = min(nearestDepth, ndc.z);
    }

    minUV = saturate(minUV);
    maxUV = saturate(maxUV);

    const float2 extent = (maxUV - minUV) * float2(Cull.HiZSize);
    const uint mip = min((uint)ceil(log2(max(max(extent.x, extent.y), 1.0f))), Cull.HiZMipCount - 1);

    const uint2 mipSize = max(Cull.HiZSize >> mip, 1u);
    const int2 texelMin = int2(minUV * float2(mipSize));
    const int2 texelMax = min(int2(maxUV * float2(mipSize)), int2(mipSize) - 1);

    // The mip is chosen so the bounds cover at most 2x2 texels
    float farthest = HiZ.Load(int3(texelMin, mip));
    farthest = max(farthest, HiZ.Load(int3(texelMax.x, texelMin.y, mip)));
    farthest = max(farthest, HiZ.Load(int3(texelMin.x, texelMax.y, mip)));
    farthest = max(farthest, HiZ.Load(int3(texelMax, mip)));

    return nearestDepth > farthest;
}

// Appends the draw to the list of its class and index pool (0: the non-indexed list). Every lane of a wave shares the
// view (dispatch y), so one atomic per list and wave reserves the wave's records.
// Must be reached by the whole wave (no early returns before it).
void AppendArgs(uint argsBase, uint drawIndex, uint drawClass, Mesh mesh, uint instanceCount, uint indexPool, bool visible)
{
    uint key = visible ? indexPool * RasterDrawClass::Count + drawClass : ~0u;

    // One iteration per list the wave appends to
    [loop]
    while (true)
    {
        const uint listKey = WaveActiveMin(key);
        if (listKey == ~0u)
            break;

        const uint2 section = Cull.Lists[listKey].xy;
        const uint listBase = argsBase + section.x;
        const uint countIndex = argsBase / Cull.MaxDraws * RasterDrawLists::Count + listKey;

        const bool append = key == listKey;
        const uint waveCount = WaveActiveCountBits(append);
        const uint waveOffset = WavePrefixCountBits(append);

        uint waveFirst = 0;
        if (WaveIsFirstLane())
            DrawCounts.InterlockedAdd(countIndex * 4u, waveCount, waveFirst);
        const uint record = WaveReadLaneFirst(waveFirst) + waveOffset;

        if (append)
        {
            key = ~0u;

            // Sections are sized for every draw of the list, the test only protects the next section
            if (record >= section.y)
                continue;

            if (indexPool == 0)
            {
                DrawIndirectCommand cmd;
                cmd.DrawIndex = drawIndex;
                cmd.VertexCount = (uint)mesh.NumTriangles * 3u;
                cmd.InstanceCount = instanceCount;
                cmd.StartVertexLocation = 0u;
                cmd.StartInstanceLocation = 0u;
                Args[listBase + record] = cmd;
            }
            else
            {
                DrawIndexedIndirectCommand cmd;
                cmd.DrawIndex = drawIndex;
                cmd.IndexCountPerInstance = (uint)mesh.NumTriangles * 3u;
                cmd.InstanceCount = instanceCount;
                cmd.StartIndexLocation = mesh.IndexOffset / 2u;
                cmd.BaseVertexLocation = 0;
                cmd.StartInstanceLocation = 0u;
                IndexedArgs[listBase + record] = cmd;
            }
        }
    }
}

// Id of the index pool the mesh's indices sit in, 0 when the raster can't draw it indexed. As IndexPools::Update.
uint GetIndexPool(Mesh mesh)
{
    const uint indexID = mesh.IndexID;
    const uint pool = (IndexPoolTable.Load(indexID & ~3u) >> ((indexID & 3u) * 8u)) & 0xFFu;

    if (Cull.Indexed == 0 || pool > RasterIndexPools::Max || (mesh.IndexOffset & 1u) != 0)
        return 0;

    return pool;
}

WAVE_SIZE(32)
[numthreads(64, 1, 1)]
void Main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint drawIndex = min(dispatchThreadID.x, Cull.NumDraws - 1u);
    const uint viewIndex = dispatchThreadID.y;

    // Lanes past the last draw stay for AppendArgs' wave ops and append nothing
    const bool inRange = dispatchThreadID.x < Cull.NumDraws;

    const uint packed = MeshSlotRemap.Load(drawIndex * 4u);
    const uint geometrySlot = packed & 0xFFFFu;
    const uint instanceIndex = packed >> 16;

    const Mesh mesh = Meshes[geometrySlot];
    const Properties props = PropertiesBuffer.Load<Properties>(mesh.MeshID * sizeof(Properties));

    const uint drawClass = Classify(mesh, props);
    const uint indexPool = GetIndexPool(mesh);
    const uint instanceCount = (mesh.Type == MeshType::MergedInstance) ? max(mesh.InstanceCount, 1u) : 1u;

    const float4 bound = GetBound(geometrySlot, instanceIndex, mesh);

    const uint bitWord = (drawIndex >> 5) * 4u;
    const uint bitMask = 1u << (drawIndex & 31u);

    if (Cull.Phase == 0)
    {
        const RasterView view = Views[viewIndex];

        bool visible = inRange && drawClass != ~0u;

        if ((view.Flags & RasterViewFlags::Shadow) != 0)
        {
            const uint casterFlag = (view.Flags & RasterViewFlags::SunShadow) != 0 ? ShaderFlags::kCastSunShadows : ShaderFlags::kCastShadows;
            visible = visible && (props.ShaderFlags & casterFlag) != 0;
        }

        visible = visible && FrustumTest(view, bound.xyz - Camera.Position, bound.w);

        if (visible && (view.Flags & RasterViewFlags::ReceiverCull) != 0)
            visible = ReceiverTest(view, bound.xyz - Camera.Position, bound.w);

        if (visible && (view.Flags & RasterViewFlags::OcclusionCull) != 0)
        {
            if (HiZOccluded(view.PrevViewProj, bound.xyz - Camera.PositionPrev, bound.w))
            {
                visible = false;
                OccludedBits.InterlockedOr(bitWord, bitMask);
            }
        }

        AppendArgs(view.ArgsBase, drawIndex, drawClass, mesh, instanceCount, indexPool, visible);
    }
    else
    {
        // Recovery: only the main view (view 0) runs this phase
        const RasterView view = Views[0];

        bool visible = inRange && (OccludedBits.Load(bitWord) & bitMask) != 0;
        visible = visible && !HiZOccluded(view.ViewProj, bound.xyz - Camera.Position, bound.w);

        AppendArgs(Cull.RecoveryArgsBase, drawIndex, drawClass, mesh, instanceCount, indexPool, visible);
    }
}
