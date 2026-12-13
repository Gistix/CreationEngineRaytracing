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
			m_Pools.push_back({ resource, buffer, buffer->getDesc().byteSize });
			id = static_cast<uint8_t>(m_Pools.size());
			m_PoolsChanged = true;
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

void IndexPools::Update(nvrhi::ICommandList* commandList)
{
	std::scoped_lock lock(m_Mutex);

	if (m_PoolsChanged) {
		uint64_t largest = 0;
		for (uint32_t i = 0; i < m_Pools.size(); i++) {
			if (m_Pools[i].size > largest) {
				largest = m_Pools[i].size;
				m_PrimaryId = i + 1;
			}
		}
		m_PoolsChanged = false;
	}

	if (m_TableDirty) {
		commandList->writeBuffer(m_TableBuffer, m_Table.data(), m_Table.size());
		m_TableDirty = false;
	}
}
