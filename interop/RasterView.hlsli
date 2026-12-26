#ifndef RASTER_VIEW_HLSLI
#define RASTER_VIEW_HLSLI

#include "Interop.h"

// Raster: one view per rendered depth target region (main camera, sun cascade, local shadow map).
// Matrices follow CameraData::ViewProj: mul(ViewProj, float4(worldPosition - CameraData::Position, 1)).

namespace RasterViewFlags
{
    // Main camera: jittered, draws the deferred G-buffer and owns the HiZ
    static const uint32_t Main = (1 << 0);
    // Two phase HiZ occlusion culling (only valid on the main view)
    static const uint32_t OcclusionCull = (1 << 1);
    // Shadow map view: draws only shadow casters
    static const uint32_t Shadow = (1 << 2);
    // Directional (orthographic) shadow cascade
    static const uint32_t SunShadow = (1 << 3);
    // Casters are also culled against ReceiverPlanes swept along LightDirection
    static const uint32_t ReceiverCull = (1 << 4);
    // One half of an omni light's shadow, see ParaboloidPosition in Depth.hlsl
    static const uint32_t Paraboloid = (1 << 5);
    // The half behind the light
    static const uint32_t ParaboloidBack = (1 << 6);
}

// Each view has one indirect argument list per class, the class picks the pipeline
namespace RasterDrawClass
{
    static const uint32_t Opaque = 0;     // back face culled, no pixel shader for depth
    static const uint32_t TwoSided = 1;   // no culling, no pixel shader for depth
    static const uint32_t AlphaTest = 2;  // back face culled, alpha tested pixel shader
    static const uint32_t AlphaTestTwoSided = 3;
    static const uint32_t Count = 4;
}

INTEROP_STRUCT(RasterView, 16)
{
    // Paraboloid: to light space instead
    float4x4 ViewProj;
    // Main view: last frame's unjittered view projection, relative to CameraData::PositionPrev, for the HiZ reprojection
    float4x4 PrevViewProj;
    // Camera relative, normals point inwards: inside when dot(plane.xyz, p) + plane.w >= -radius
    float4 FrustumPlanes[6];
    // left, top, width, height in pixels of the view's target
    float4 ViewportRect;
    uint Flags;
    // First indirect record of the view: viewIndex * MaxDraws, split into RasterCullConstants::Lists
    uint ArgsBase;
    // Depth target slice (0 for the main view, the shadow array slice for shadow views)
    uint Slice;
    // Paraboloid: depth is the distance to the light over its radius
    float LightRadius;
    // ReceiverCull: the region whose shadows the view holds (a sun cascade: the main camera's side planes and the
    // cascade's camera depth slab), camera relative, normals pointing inwards
    float4 ReceiverPlanes[6];
    // ReceiverCull: direction the light travels (xyz), toward larger shadow depth
    float4 LightDirection;
};
VALIDATE_CBUFFER(RasterView, 16);
VALIDATE_SIZE(RasterView, 368);

// Index buffers the raster can draw indexed from (IndexPools ids 1 to Max), each with its own lists
namespace RasterIndexPools
{
    static const uint32_t Max = 16;
}

// Lists of a view: index pool id (0: not indexed) * RasterDrawClass::Count + class
namespace RasterDrawLists
{
    static const uint32_t Count = (RasterIndexPools::Max + 1) * RasterDrawClass::Count;
}

INTEROP_STRUCT(RasterCullConstants, 16)
{
    uint NumDraws;
    uint NumViews;
    // 0: every view, main view tested against last frame's HiZ. 1: main view recovery against this frame's HiZ
    uint Phase;
    uint MaxDraws;
    uint2 HiZSize;
    uint HiZMipCount;
    // Records of the main view recovery pass start here
    uint RecoveryArgsBase;
    // 0: every draw goes to the non-indexed lists
    uint Indexed;
    uint3 Pad0;
    // Per list: first record within the view (x) and size (y). The non-indexed and the indexed lists sit in their own buffers.
    uint4 Lists[RasterDrawLists::Count];
};
VALIDATE_CBUFFER(RasterCullConstants, 16);

// Command signature of a pipeline using the indirect push constant: root constant (DrawIndex) + D3D12_DRAW_ARGUMENTS
INTEROP_STRUCT(DrawIndirectCommand, 4)
{
    uint DrawIndex;
    uint VertexCount;
    uint InstanceCount;
    uint StartVertexLocation;
    uint StartInstanceLocation;
};
VALIDATE_SIZE(DrawIndirectCommand, 20);

// Indexed lists: root constant (DrawIndex) + D3D12_DRAW_INDEXED_ARGUMENTS, from the index pool of the list
INTEROP_STRUCT(DrawIndexedIndirectCommand, 4)
{
    uint DrawIndex;
    uint IndexCountPerInstance;
    uint InstanceCount;
    uint StartIndexLocation;
    int BaseVertexLocation;
    uint StartInstanceLocation;
};
VALIDATE_SIZE(DrawIndexedIndirectCommand, 24);

#endif // RASTER_VIEW_HLSLI
