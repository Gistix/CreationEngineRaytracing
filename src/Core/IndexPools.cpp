#include "Core/IndexPools.h"

#include "Renderer.h"

IndexPools::IndexPools() :
	m_Table(kTableSize, 0)
{
	m_TableBuffer = Renderer::GetSingleton()->GetDevice()->createBuffer(nvrhi::BufferDesc()
		.setByteSize(kTableSize)
		.setCanHaveRawViews(true)
		.setDebugName("Index Pool Table")
		.enableAutomaticStateTracking(nvrhi::ResourceStates::ShaderResource));
}

void IndexPools::Register(uint32_t descriptor, ID3D12Resource* resource, nvrhi::IBuffer* buffer)
{
	if (descriptor >= kTableSize)
		return;

	uint8_t id = 0;

	if (resource && buffer && buffer->getDesc().byteSize >= kMinPoolSize) {
		std::scoped_lock lock(m_Mutex);

		auto it = eastl::find_if(m_Pools.begin(), m_Pools.end(), [&](const Pool& pool) { return pool.resource == resource; });
		if (it != m_Pools.end()) {
			id = static_cast<uint8_t>(it - m_Pools.begin() + 1);
		}
		else if (m_Pools.size() < kMaxPools) {
			m_Pools.push_back({ resource, buffer });
			id = static_cast<uint8_t>(m_Pools.size());
			logger::info("IndexPools: pool {} ({} MiB)", id, buffer->getDesc().byteSize >> 20);
		}

		if (m_Table[descriptor] != id) {
			m_Table[descriptor] = id;
			m_TableDirty = true;
		}
		return;
	}

	std::scoped_lock lock(m_Mutex);
	if (m_Table[descriptor] != id) {
		m_Table[descriptor] = id;
		m_TableDirty = true;
	}
}

void IndexPools::Update(nvrhi::ICommandList* commandList, const uint32_t* remap, uint32_t numDraws, const MeshData* meshes)
{
	std::scoped_lock lock(m_Mutex);

	// Upper bound of every list: the culling only removes draws
	eastl::array<uint32_t, kMaxPools + 1> counts{};
	for (uint32_t i = 0; i < numDraws; i++)
		counts[m_Table[meshes[remap[i] & 0xFFFF].IndexID]]++;

	uint32_t first = 0;
	for (uint32_t i = 0; i < RasterIndexPools::Max; i++) {
		m_Sections[i] = { first, counts[i + 1] };
		m_SectionBuffers[i] = i < m_Pools.size() ? m_Pools[i].buffer.Get() : nullptr;
		first += counts[i + 1];
	}

	if (m_TableDirty) {
		commandList->writeBuffer(m_TableBuffer, m_Table.data(), m_Table.size());
		m_TableDirty = false;
	}
}
