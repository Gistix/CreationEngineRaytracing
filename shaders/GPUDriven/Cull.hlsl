// GPU driven raster culling: one thread per (draw record, view).
// Writes one DrawIndirectCommand per (view, class, draw); culled or other class records draw zero instances.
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

RWStructuredBuffer<DrawIndirectCommand> Args        : register(u0);
RWByteAddressBuffer                 OccludedBits    : register(u1);

// Draw class, or ~0u when the GPU driven raster doesn't own the draw (it stays with the game)
// Must agree with Util::Culling::ShouldCullForRaster, which removes the same geometry from the game's passes.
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

    if ((props.AlphaFlags & AlphaFlags::Test) != 0)
        return RasterDrawClass::AlphaTest;

    if ((props.ShaderFlags & ShaderFlags::kTwoSided) != 0)
        return RasterDrawClass::TwoSided;

    return RasterDrawClass::Opaque;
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

void WriteArgs(uint argsBase, uint drawIndex, uint drawClass, uint vertexCount, uint instanceCount)
{
    [unroll]
    for (uint c = 0; c < RasterDrawClass::Count; c++)
    {
        DrawIndirectCommand cmd;
        cmd.DrawIndex = drawIndex;
        cmd.VertexCount = vertexCount;
        cmd.InstanceCount = (c == drawClass) ? instanceCount : 0u;
        cmd.StartVertexLocation = 0u;
        cmd.StartInstanceLocation = 0u;

        Args[argsBase + c * Cull.MaxDraws + drawIndex] = cmd;
    }
}

WAVE_SIZE(32)
[numthreads(64, 1, 1)]
void Main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint drawIndex = dispatchThreadID.x;
    const uint viewIndex = dispatchThreadID.y;

    if (drawIndex >= Cull.NumDraws)
        return;

    const uint packed = MeshSlotRemap.Load(drawIndex * 4u);
    const uint geometrySlot = packed & 0xFFFFu;
    const uint instanceIndex = packed >> 16;

    const Mesh mesh = Meshes[geometrySlot];
    const Properties props = PropertiesBuffer.Load<Properties>(mesh.MeshID * sizeof(Properties));

    const uint drawClass = Classify(mesh, props);
    const uint vertexCount = (uint)mesh.NumTriangles * 3u;
    const uint instanceCount = (mesh.Type == MeshType::MergedInstance) ? max(mesh.InstanceCount, 1u) : 1u;

    // Instance (cluster) bound: every draw of the cluster shares it.
    // TODO: per-mesh bounds would cull far tighter on large clusters (whole buildings, landscape quads)
    const float4 bound = InstanceBounds[instanceIndex];

    const uint bitWord = (drawIndex >> 5) * 4u;
    const uint bitMask = 1u << (drawIndex & 31u);

    if (Cull.Phase == 0)
    {
        const RasterView view = Views[viewIndex];

        bool visible = drawClass != ~0u;

        // TODO: shadow views should also skip non casters; Properties carries no cast shadow flag yet
        visible = visible && FrustumTest(view, bound.xyz - Camera.Position, bound.w);

        if (visible && (view.Flags & RasterViewFlags::OcclusionCull) != 0)
        {
            if (HiZOccluded(view.PrevViewProj, bound.xyz - Camera.PositionPrev, bound.w))
            {
                visible = false;
                OccludedBits.InterlockedOr(bitWord, bitMask);
            }
        }

        WriteArgs(view.ArgsBase, drawIndex, drawClass, vertexCount, visible ? instanceCount : 0u);
    }
    else
    {
        // Recovery: only the main view (view 0) runs this phase
        const RasterView view = Views[0];

        bool visible = (OccludedBits.Load(bitWord) & bitMask) != 0;
        visible = visible && !HiZOccluded(view.ViewProj, bound.xyz - Camera.Position, bound.w);

        WriteArgs(Cull.RecoveryArgsBase, drawIndex, drawClass, vertexCount, visible ? instanceCount : 0u);
    }
}
