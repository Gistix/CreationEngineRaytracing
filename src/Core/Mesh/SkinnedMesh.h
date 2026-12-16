#pragma once

#include "Core/Mesh/BaseMesh.h"
#include "Types/TreeAnim.h"
#include "Constants.h"
#include "Interop/BoneTransform.hlsli"

class SkinnedMesh : public BaseMesh
{
	eastl::vector<BufferDescriptor> m_IndexBuffers;
public:
	SkinnedMesh(RE::BSTriShape* bsTriShape, nvrhi::ICommandList* commandList);

	virtual SkinnedMesh* AsSkinnedMesh() override { return this; }

	bool IsUpdatable() const override { return true; }

	const eastl::vector<GeometryEntry>& GetGeometryEntries() const override {
		if (m_Flags.none(Flags::DismemberSkinInstance))
			return BaseMesh::GetGeometryEntries();

		return m_VisibleGeometryEntries;
	}

	// Copies raw boneWorld transforms from the game skin instance (no matrix math — that moves to GPU).
	// Returns true if the pose advanced this frame. Must be called while the trishape is alive (traversal).
	void Update(nvrhi::ICommandList* commandList) override;
	virtual void SetSkinningBufferStates(nvrhi::ICommandList* commandList, bool writing);
	void CollectOwnedBuffers(OwnedBufferStats& stats) const override;

	uint32_t GetBoneCount() const { return static_cast<uint32_t>(m_BoneWorlds.size()); }

	const eastl::vector<NiTransformPacked>& GetBoneWorlds() const { return m_BoneWorlds; }
	const eastl::vector<NiTransformPacked>& GetSkinToBones() const { return m_SkinToBones; }

	NiTransformPacked GetGeometryWorldInverse() const {
		NiTransformPacked r;
		r.Rot0_Scale = m_GeomInv_Rot0_Scale;
		r.Rot1       = m_GeomInv_Rot1;
		r.Rot2       = m_GeomInv_Rot2;
		r.Translate  = m_GeomInv_Translate;
		return r;
	}

	// Shared bindless slot addressing the original (VertexCopy), live (Vertex/VertexWrite) and
	// prev-position (PrevPosition/PrevPositionWrite) buffers; consumed by the skinning pass.
	uint32_t GetSkinningSlot() const { return m_VertexBuffer.m_Descriptor.Get(); }

	uint32_t GetVertexCount() const { return m_VertexCount; }

	// Half-precision skins keep full-precision skinned positions in a float4 buffer read by the BLAS and shading.
	bool HasFloatPositions() const { return m_FloatPositionBuffer != nullptr; }
	uint32_t GetDynamicIndex() const override { return m_FloatPositionBuffer ? m_FloatPositionDescriptor.Get() : 0u; }
	uint16_t GetMeshDataFlags() const override { return m_FloatPositionBuffer ? static_cast<uint16_t>(MeshDataFlags::FloatPositions) : 0; }

	// The live positions predate last frame (the raster skipped the skin while no view could see it).
	bool ResetsHistory() const { return m_ResetHistory; }

	bool GetModelSpaceNormal() const { return m_ModelSpaceNormal; }

	void Suspend() override;

	// True when the skinning input comes from the animated position buffer (VertexAnimation output)
	// instead of the native rest-pose positions.
	bool HasAnimatedPositions() const { return m_AnimatedPositionBuffer != nullptr; }

	uint16_t GetIndexID(size_t geometryIndex) const override { 
		// Segmented geometry entries are ranges of the one index buffer.
		if (m_IsSegmented)
			return m_IndexBuffers.empty() ? 0 : static_cast<uint16_t>(m_IndexBuffers[0].m_Descriptor.Get());

		if (m_Flags.none(Flags::DismemberSkinInstance))
			return static_cast<uint16_t>(m_IndexBuffers[geometryIndex].m_Descriptor.Get());

		if (geometryIndex >= m_VisibleGeometrySourceIndices.size())
			return 0;

		return static_cast<uint16_t>(m_IndexBuffers[m_VisibleGeometrySourceIndices[geometryIndex]].m_Descriptor.Get());
	}

	uint16_t GetVertexID() const override { return static_cast<uint16_t>(m_VertexBuffer.m_Descriptor.Get()); }

	uint16_t GetGeometryIndex(size_t i) const override {
		const auto& entries = m_Flags.all(Flags::DismemberSkinInstance)
			? static_cast<const eastl::vector<GeometryEntry>&>(m_VisibleGeometryEntries)
			: m_GeometryEntries;
		return i < entries.size() ? entries[i].geometryIndex : UINT16_MAX;
	}
protected:
	// Non-building constructor for derived meshes that supply their own vertex buffer (e.g. DynamicMesh).
	SkinnedMesh() = default;

	// Builds the per-partition index buffers + geometry descs using the supplied vertex buffer.
	// requireSharedNativeVertexBuffer enforces that every partition references the same native vertex buffer (static skins);
	// dynamic meshes supply their own buffer and pass false.
	// positionFormat overrides the format derived from the vertex desc (dynamic meshes supply float4 positions).
	bool BuildSkinned(RE::BSTriShape* bsTriShape, nvrhi::IBuffer* vertexBuffer, uint16_t vertexStride, bool requireSharedNativeVertexBuffer,
		nvrhi::Format positionFormat = nvrhi::Format::UNKNOWN);

	// Populates m_SkinToBones from the static skin data, called once during construction.
	void InitSkinToBones(RE::BSGeometry* geometry);

	// Initialize dismember skin instance
	void InitDismemberSkin(RE::NiObject* skinInstance);

	// Creates the live (skinning output) byte-address UAV buffer seeded from the CPU rest-pose data, plus
	// the prev-position buffer, and registers original/live/prev-position at the shared slot. Repoints the RT
	// read (VertexDescriptors) to the live buffer.
	bool CreateSkinningBuffers(nvrhi::ICommandList* commandList, RE::BSGraphics::TriShape* sourceTriShape, uint32_t vertexCount, uint16_t vertexStride);

	void RefreshVisibleGeometryCache();

	// Creates the pre-skin float4 position buffer written by VertexAnimation and read by Skinning,
	// registered at the shared slot.
	bool CreateAnimatedPositionBuffer();

	// Refreshes the vertex animation source (e.g. uploads dynamic morphs); returns true when it changed.
	virtual bool UpdateAnimationSource([[maybe_unused]] nvrhi::ICommandList* commandList) { return false; }

	// Queues the VertexAnimation pass when the pre-skin positions must be re-evaluated this frame.
	bool QueueVertexAnimation(nvrhi::ICommandList* commandList);

	// One entry per skin partition.
	eastl::vector<bool> m_PartitionVisibility;

	mutable eastl::vector<GeometryEntry> m_VisibleGeometryEntries;
	mutable eastl::vector<size_t> m_VisibleGeometrySourceIndices;

	// Native (rest-pose) byte-address vertex buffer; the original source consumed by the skinning pass.
	BufferDescriptor m_VertexBuffer;

	// Maps each emitted geometry desc back to its source skin partition index.
	eastl::vector<size_t> m_GeometryPartitionIndices;

	// Live (skinning output) byte-address vertices read by the RT path; copy of the native original buffer.
	nvrhi::BufferHandle m_LiveVertexBuffer;

	// Previous skinned positions for per-vertex motion vectors.
	nvrhi::BufferHandle m_PrevPositionBuffer;

	// Pre-skin model-space positions (float4) produced by VertexAnimation; null when not animated.
	nvrhi::BufferHandle m_AnimatedPositionBuffer;

	// Full-precision skinned positions (float4, [current | previous]) for half-precision layouts; null otherwise.
	nvrhi::BufferHandle m_FloatPositionBuffer;
	DescriptorHandle m_FloatPositionDescriptor;

	bool CreateFloatPositionBuffer(uint32_t vertexCount);

	// Vanilla TREE_ANIM sway applied before skinning (skinned tree leaves).
	TreeAnimState m_TreeAnim;
	bool m_IsTreeAnim = false;

	uint32_t m_VertexCount = 0;

	// Raw boneWorld transforms (one per bone), copied from the engine each frame the pose advances.
	eastl::vector<NiTransformPacked> m_BoneWorlds;

	// Static skinToBone transforms (one per bone), populated once at creation from skinData.
	eastl::vector<NiTransformPacked> m_SkinToBones;

	// Per-frame geometry-world-inverse (flattened to avoid alignas(16) on the class).
	float4 m_GeomInv_Rot0_Scale;
	float4 m_GeomInv_Rot1;
	float4 m_GeomInv_Rot2;
	float4 m_GeomInv_Translate;

	// Skin instance frame id of the last pose we processed (skip work when the animation hasn't advanced).
	uint32_t m_SkinFrameID = Constants::INVALID_FRAME_ID;

	// Raster only: skins outside every raster view aren't posed, and poses that stopped changing aren't skinned again
	// once the previous positions have caught up with the live ones.
	bool m_RasterSkipped = false;
	bool m_ResetHistory = false;
	bool m_PoseSettled = false;

	bool m_ModelSpaceNormal = false;

	// Segmented skins (Fallout 4 sub-index bodies and armor, dynamic shapes with dismemberment caps): one geometry
	// entry per drawn segment range, all over the single index buffer, rebuilt when the drawn ranges change.
	bool m_IsSegmented = false;
#if defined(FALLOUT4)
	eastl::vector<Util::Geometry::SegmentRange> m_SegmentRanges;
	eastl::vector<Util::Geometry::SegmentRange> m_PendingSegmentRanges;
	nvrhi::IBuffer* m_SegmentVertexBuffer = nullptr;
	uint16_t m_SegmentVertexStride = 0;
	nvrhi::Format m_SegmentVertexFormat = nvrhi::Format::UNKNOWN;

	// BSSubIndexTriShape custom index buffer m_IndexBuffers[0] wraps, or null for the renderer data's own.
	RE::BSGraphics::IndexBuffer* m_CustomIndexBuffer = nullptr;

	// Rebuilds m_GeometryEntries from m_SegmentRanges, reusing geometry slots of ranges that remain.
	void RebuildSegmentGeometry();
#endif
};
