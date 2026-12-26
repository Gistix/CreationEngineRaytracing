#pragma once

#include <PCH.h>

#include "Mesh.hlsli"
#include "Properties.hlsli"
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

	// One of the draw lists every view has, per pool id (0: not indexed) and RasterDrawClass. The non-indexed and the
	// indexed lists fill a buffer each, so neither exceeds the draw count.
	struct Section
	{
		uint32_t first = 0;
		// Upper bounds, the culling only removes draws
		uint32_t count = 0;
		uint32_t localCasters = 0;
		uint32_t sunCasters = 0;
	};

	// Uploads the table when it changed and sizes the sections from this frame's draws, as Cull.hlsl sorts them.
	// remap: packed (instance << 16) | geometry slot per draw, meshes: the mesh data by geometry slot, properties: by mesh id.
	void Update(nvrhi::ICommandList* commandList, const uint32_t* remap, uint32_t numDraws, const MeshData* meshes, const PropertiesData* properties, bool indexed);

	nvrhi::IBuffer* GetTable() const { return m_TableBuffer; }
	// By list, pool id * RasterDrawClass::Count + class, as of the last Update
	const Section& GetSection(uint32_t list) const { return m_Sections[list]; }
	// By pool id, null for 0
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
	eastl::array<Section, RasterDrawLists::Count> m_Sections{};
	eastl::array<nvrhi::IBuffer*, RasterIndexPools::Max + 1> m_SectionBuffers{};
};
