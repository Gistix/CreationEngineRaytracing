#ifndef VERTEX_ANIMATION_HLSL
#define VERTEX_ANIMATION_HLSL

#include "Interop.h"
#include "interop/VertexDesc.hlsli"
#include "interop/Transform.hlsli"

namespace VertexAnimation
{
    namespace Flags
    {
        // Vanilla TREE_ANIM: shift along the vertex normal, weighted by vertex color alpha.
        static const uint32_t TreeAnim = (1 << 0);
        // Rest positions come from the CPU-uploaded dynamic float4 buffer (BSDynamicTriShape morphs)
        // instead of the native vertex buffer.
        static const uint32_t DynamicSource = (1 << 1);
        // Write pre-skin positions to the animated position buffer; Skinning produces the final vertices.
        // Without it the pass writes the final live vertices and previous positions itself.
        static const uint32_t SkinnedOutput = (1 << 2);
    }
}

INTEROP_STRUCT(VertexAnimationData, 4)
{
	// Shared bindless slot for the original (rest-pose), live, prev-position and animated position buffers.
	uint Index;
	// Dynamic float4 source buffer slot (DynamicSource only).
	uint DynamicIndex;
	uint VertexCount;
	uint Flags;
	// Native packed vertex layout of the original buffer (and of the live buffer when not skinned).
	VertexDesc VertexDesc;
	uint Pad0;
	uint Pad1;
	// TreeAnim: x = leaf frequency * wind magnitude, y = leaf amplitude, z = timer, w = unused.
	float4 Params;
};
VALIDATE_ALIGNMENT(VertexAnimationData, 4);
VALIDATE_SIZE(VertexAnimationData, 48);

namespace GrassWind
{
    namespace Flags
    {
        // Expand the native blade indices into the group index buffer (once, at group creation).
        static const uint32_t WriteIndices = (1 << 0);
    }
}

// One merged grass group (N instances x V blade vertices). Swayed positions are written in blade (instance-local)
// space for shading, so the per-instance transforms in the instance transform pool stay valid, and in group
// space for the group's single BLAS geometry.
INTEROP_STRUCT(GrassWindData, 4)
{
	// Original (native) blade vertices in the VertexCopy table; the same slot in the VertexWrite table holds
	// the expanded group index buffer.
	uint Index;
	// Output float4 positions in the dynamic vertex table: [blade current N*V | blade previous N*V | group N*V].
	uint DynamicIndex;
	uint VertexCount;
	uint InstanceCount;
	uint InstanceTransformBase;
	uint TriangleCount;
	// Native 16-bit blade indices in the VertexCopy table (raw view of the whole buffer) and their byte offset.
	uint IndexSlot;
	uint IndexByteOffset;
	uint Flags;
	uint Pad0;
	// Native packed blade vertex layout.
	VertexDesc VertexDesc;
	// Wind displacement direction (vanilla WindVector.xy, z = 0) taken through the shape-local rotation/scale,
	// i.e. the space the instance transform pool outputs. w = wind strength (WindVector.z).
	float4 Wind;
	// x = WindTimer, y = PreviousWindTimer, z = wave frequency, w = constant lean added to the wave.
	float4 Timers;
	// Inverse shape-local transform: recovers the instance origin (InstanceData1.xy) from the pool transform.
	INTEROP_ROW_MAJOR(float3x4) InverseShapeLocal;
};
VALIDATE_ALIGNMENT(GrassWindData, 4);
VALIDATE_SIZE(GrassWindData, 128);

// Every grass group has its own dispatch, sized to its vertices.
INTEROP_STRUCT(GrassWindConstants, 4)
{
	uint GroupIndex;
};
VALIDATE_ALIGNMENT(GrassWindConstants, 4);
VALIDATE_SIZE(GrassWindConstants, 4);

#endif
