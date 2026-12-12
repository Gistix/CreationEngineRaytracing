#ifndef RASTER_VIEW_HLSLI
#define RASTER_VIEW_HLSLI

#include "Interop.h"

// GPU driven raster: one view per rendered depth target region (main camera, sun cascade, local shadow map).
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
}

// Each view has one indirect argument list per class, the class picks the pipeline
namespace RasterDrawClass
{
    static const uint32_t Opaque = 0;     // back face culled, no pixel shader for depth
    static const uint32_t TwoSided = 1;   // no culling, no pixel shader for depth
    static const uint32_t AlphaTest = 2;  // no culling, alpha tested pixel shader
    static const uint32_t Count = 3;
}

INTEROP_STRUCT(RasterView, 16)
{
    float4x4 ViewProj;
    // Main view: last frame's unjittered view projection, relative to CameraData::PositionPrev, for the HiZ reprojection
    float4x4 PrevViewProj;
    // Camera relative, normals point inwards: inside when dot(plane.xyz, p) + plane.w >= -radius
    float4 FrustumPlanes[6];
    // left, top, width, height in pixels of the view's target
    float4 ViewportRect;
    uint Flags;
    // First indirect record of the view: ((viewIndex * RasterDrawClass::Count + class) * MaxDraws) + drawIndex
    uint ArgsBase;
    // Depth target slice (0 for the main view, the shadow array slice for shadow views)
    uint Slice;
    uint Pad0;
};
VALIDATE_CBUFFER(RasterView, 16);
VALIDATE_SIZE(RasterView, 256);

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

#endif // RASTER_VIEW_HLSLI
