#pragma once

#include "Core/Mesh/SkinnedMesh.h"
#include "Framework/DescriptorTableManager.h"

class DynamicMesh : public SkinnedMesh
{
	// Live (skinning output) float4 positions; read by the BLAS/RT path.
	nvrhi::BufferHandle m_DynamicBuffer;

	// Original (morph) float4 positions copied from the game; VertexAnimation source, which writes the
	// pre-skin animated positions the skinning pass consumes.
	nvrhi::BufferHandle m_OriginalDynamicBuffer;

	// Dynamic bindless slot: original in DynamicVertexReadDescriptors (SRV), live in DynamicVertexWriteDescriptors (UAV).
	DescriptorHandle m_DynamicDescriptor;

	// CPU staging copy used to detect changes (lazy) and feed the GPU upload.
	eastl::vector<uint8_t> m_DynamicData;

	bool m_NeedsUpload = false;

#if defined(FALLOUT4)
	// Bytes per vertex of the engine's half-precision dynamic positions.
	uint32_t m_DynamicStride = 0;

	// Raw half data from the last conversion; most morph data is unchanged between frames, and comparing it
	// is far cheaper than widening every vertex.
	eastl::vector<uint8_t> m_SourceData;
#endif
public:
	DynamicMesh(RE::BSDynamicTriShape* bsDynamicTriShape, nvrhi::ICommandList* commandList);

	virtual DynamicMesh* AsDynamicMesh() override { return this; }

	virtual SkinnedMesh* AsSkinnedMesh() override { return nullptr; }

	// Shared bindless slot for the dynamic float4 buffers (original SRV + live UAV).
	uint32_t GetDynamicIndex() const override { return m_DynamicDescriptor.Get(); }

	// Position-less layouts keep their positions in the live float4 buffer.
	uint16_t GetMeshDataFlags() const override
	{
		return VertexDesc(GetVertexDescRaw()).HasFlag(VertexFlags::Vertex) ? 0 : static_cast<uint16_t>(MeshDataFlags::FloatPositions);
	}

	// Called by hook (Skyrim) or Update (Fallout 4)
	void UpdateDynamicData(void* dynamicData, uint32_t dataSize);

#if defined(FALLOUT4)
	// Fallout 4 has no dynamic data hook; re-read the morphs while the shape is visited.
	void Update(nvrhi::ICommandList* commandList) override;
#endif

	void SetSkinningBufferStates(nvrhi::ICommandList* commandList, bool writing) override;
	void CollectOwnedBuffers(OwnedBufferStats& stats) const override;

	bool IsUpdatable() const override { return true; }

protected:
	// Uploads the latest morph positions when the game changed them.
	bool UpdateAnimationSource(nvrhi::ICommandList* commandList) override;
};
