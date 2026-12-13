#pragma once

#include <PCH.h>

// The D3D12 resources behind the triangle (index) descriptors, for indexed raster draws.
// Fallout 4 packs mesh indices (and vertices) into large shared geometry buffers. Every such buffer is a pool, and
// the raster binds the largest one as its index buffer and draws the meshes inside it indexed (mesh-local 16-bit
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

	// Uploads the table when it changed and picks the primary (largest) pool
	void Update(nvrhi::ICommandList* commandList);

	nvrhi::IBuffer* GetTable() const { return m_TableBuffer; }
	// Pool id the raster draws indexed, 0 when there is none
	uint32_t GetPrimaryId() const { return m_PrimaryId; }
	nvrhi::IBuffer* GetPrimaryBuffer() const { return m_PrimaryId ? m_Pools[m_PrimaryId - 1].buffer.Get() : nullptr; }

private:
	struct Pool
	{
		ID3D12Resource* resource = nullptr;
		nvrhi::BufferHandle buffer;
		uint64_t size = 0;
	};

	std::mutex m_Mutex;
	eastl::vector<Pool> m_Pools;
	eastl::vector<uint8_t> m_Table;
	bool m_TableDirty = true;
	bool m_PoolsChanged = false;

	nvrhi::BufferHandle m_TableBuffer;
	uint32_t m_PrimaryId = 0;
};
