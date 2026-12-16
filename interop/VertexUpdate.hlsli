#ifndef VERTEX_UPDATE_HLSL
#define VERTEX_UPDATE_HLSL

#include "Interop.h"
#include "interop/VertexDesc.hlsli"

namespace Skinning
{
    namespace MeshFlags
    {
        static const uint32_t None = 0;
        static const uint32_t Dynamic = (1 << 0);
        static const uint32_t ModelSpaceNormal = (1 << 1);
        static const uint32_t Animated = (1 << 2);
        // Also write full-precision skinned positions to the float4 dynamic position buffer (dynamicIndex).
        static const uint32_t FloatPositions = (1 << 3);
        // The live positions are from an older frame: write the new ones as the previous positions too (no motion).
        static const uint32_t ResetHistory = (1 << 4);
    }
	
    namespace DirtyFlags
    {
        static const uint32_t None = 0;
        static const uint32_t Transform = (1 << 0);
        static const uint32_t Skin = (1 << 1);
        static const uint32_t Vertex = (1 << 2);
        static const uint32_t Visibility = (1 << 3);
        static const uint32_t Material = (1 << 4);
        static const uint32_t Mesh = (1 << 5);
    }

    // Vertices per thread group, and groups per row of the 2D dispatch (one dimension is limited to 65535)
    static const uint32_t GroupSize = 32;
    static const uint32_t GroupsPerRow = 1024;
}

// Push constants of BoneCompute and Skinning
INTEROP_STRUCT(SkinningConstants, 4)
{
	uint NumMeshes;
	// Total bones (BoneCompute) or thread groups (Skinning)
	uint Count;
};
VALIDATE_SIZE(SkinningConstants, 8);

INTEROP_STRUCT(VertexUpdateData, 4)
{
	// Shared bindless slot for the original (rest-pose), live (output) and prev-position buffers.
	uint index;
	// Dynamic float4 position buffer slot (lives in DynamicMesh; 0 for non-dynamic meshes).
	uint dynamicIndex;
	uint updateFlags;
	uint vertexCount;
	uint boneOffset;
	uint meshFlags;
	uint numMatrices;
	// Native packed vertex layout used to read the original buffer and write the live buffer.
	VertexDesc VertexDesc;
	// Thread groups of the meshes before this one
	uint firstGroup;
	uint Pad1;
	uint Pad2;
};
VALIDATE_ALIGNMENT(VertexUpdateData, 4);
VALIDATE_SIZE(VertexUpdateData, 48);

#endif