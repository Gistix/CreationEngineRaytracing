#include "Core/IndexPools.h"

#include "Core/Skyrim/Properties.h"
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

void IndexPools::Update(nvrhi::ICommandList* commandList, const uint32_t* remap, uint32_t numDraws, const MeshData* meshes, const PropertiesData* properties, bool indexed)
{
	std::scoped_lock lock(m_Mutex);

	m_Sections.fill({});
	for (uint32_t i = 0; i < numDraws; i++) {
		const auto& mesh = meshes[remap[i] & 0xFFFF];
		if (mesh.MeshID >= Constants::NUM_MESHES_MAX)
			continue;
		const auto& props = properties[mesh.MeshID];

		uint32_t pool = indexed && (mesh.IndexOffset & 1) == 0 ? m_Table[mesh.IndexID] : 0;
		if (pool > RasterIndexPools::Max)
			pool = 0;

		const bool twoSided = (props.ShaderFlags & Properties::kTwoSided) != 0;
		const bool alphaTest = (props.AlphaFlags & Properties::Test) != 0;
		const uint32_t drawClass = alphaTest ? (twoSided ? RasterDrawClass::AlphaTestTwoSided : RasterDrawClass::AlphaTest) :
		                                       (twoSided ? RasterDrawClass::TwoSided : RasterDrawClass::Opaque);

		auto& section = m_Sections[pool * RasterDrawClass::Count + drawClass];
		section.count++;
		section.localCasters += (props.ShaderFlags & Properties::kCastShadows) != 0;
		section.sunCasters += (props.ShaderFlags & Properties::kCastSunShadows) != 0;
	}

	uint32_t first = 0;
	for (uint32_t list = 0; list < RasterDrawLists::Count; list++) {
		// The indexed lists start over in their own buffer
		if (list == RasterDrawClass::Count)
			first = 0;
		m_Sections[list].first = first;
		first += m_Sections[list].count;
	}

	for (uint32_t pool = 1; pool <= RasterIndexPools::Max; pool++)
		m_SectionBuffers[pool] = pool <= m_Pools.size() ? m_Pools[pool - 1].buffer.Get() : nullptr;

	if (m_TableDirty) {
		commandList->writeBuffer(m_TableBuffer, m_Table.data(), m_Table.size());
		m_TableDirty = false;
	}
}
