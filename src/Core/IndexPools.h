#pragma once

#include <PCH.h>

#include "Mesh.hlsli"
#include "RasterView.hlsli"

// The D3D12 resources behind the triangle (index) descriptors, for indexed raster draws.
// Fallout 4 packs mesh indices (and vertices) into several large shared geometry buffers. Every such buffer is a pool,
// and the raster binds each one in turn as its index buffer and draws the meshes inside it indexed (mesh-local 16-bit
// indices from Mesh::IndexOffset); meshes anywhere else keep the non-indexed vertex pulling path.
// The table maps each triangle descriptor to its pool id (0: not in a pool), one byte per descriptor.
class IndexPools
{
public:
	// Buffers smaller than this are per-mesh buffers (Skyrim, CERT's own), never pools: a pool's handle is kept alive
	static constexpr uint64_t kMinPoolSize = 16ull << 20;
	static constexpr uint32_t kMaxPools = 255;
	static constexpr uint32_t kTableSize = 1u << 16;  // one entry per uint16_t descriptor index

	IndexPools();

	// Every index descriptor creation, pool or not: a descriptor slot reused by a non-pool buffer must read 0 again
	void Register(uint32_t descriptor, ID3D12Resource* resource, nvrhi::IBuffer* buffer);

	// A pool's section of an indexed draw list: every list is split by pool, so the sections never exceed the draw count
	struct Section
	{
		uint32_t first = 0;
		uint32_t count = 0;
	};

	// Uploads the table when it changed and sizes the sections from this frame's draws.
	// remap: packed (instance << 16) | geometry slot per draw, meshes: the mesh data by geometry slot.
	void Update(nvrhi::ICommandList* commandList, const uint32_t* remap, uint32_t numDraws, const MeshData* meshes);

	nvrhi::IBuffer* GetTable() const { return m_TableBuffer; }
	// By pool index (id - 1), as of the last Update
	const Section& GetSection(uint32_t pool) const { return m_Sections[pool]; }
	nvrhi::IBuffer* GetBuffer(uint32_t pool) const { return m_SectionBuffers[pool]; }

private:
	struct Pool
	{
		ID3D12Resource* resource = nullptr;
		nvrhi::BufferHandle buffer;
	};

	std::mutex m_Mutex;
	eastl::vector<Pool> m_Pools;
	eastl::vector<uint8_t> m_Table;
	bool m_TableDirty = true;

	nvrhi::BufferHandle m_TableBuffer;
	eastl::array<Section, RasterIndexPools::Max> m_Sections{};
	eastl::array<nvrhi::IBuffer*, RasterIndexPools::Max> m_SectionBuffers{};
};
