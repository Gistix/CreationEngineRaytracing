#include "Core/Material/MaterialBase.h"
#include "Core/MaterialManager.h"
#include "Util.h"
#include "Renderer.h"

MaterialBase::MaterialBase(RE::BSShaderMaterial* shaderMaterial, uint64_t offset)
{
	m_Offset = offset;
	m_HashKey = shaderMaterial->hashKey;

	m_Data = eastl::make_unique<Data>();

	UpdateData(shaderMaterial);
}

MaterialBase::~MaterialBase()
{
	if (m_AllocatedSize == 0)
		return;

	auto managerPtr = m_Manager.lock();
	if (!managerPtr) {
		logger::error("Missing material manager during material destruction");
		return;
	}

	managerPtr->Release(m_Offset, m_AllocatedSize);
}

void MaterialBase::SetManager(const eastl::shared_ptr<MaterialManager>& managerPtr)
{
	m_Manager = managerPtr;
}

void MaterialBase::UpdateData(RE::BSShaderMaterial* shaderMaterial)
{
	auto data = m_Data.get();

	data->Type = Type::Lighting;
	data->Feature = static_cast<uint16_t>(shaderMaterial->GetFeature());

	data->TexCoordOffset = Util::Math::Float2(shaderMaterial->texCoordOffset[0]);
	data->TexCoordScale = Util::Math::Float2(shaderMaterial->texCoordScale[0]);
	data->TexLODBias = 0.0f;
}

void MaterialBase::UpdateTextures([[ maybe_unused ]] RE::BSShaderMaterial* shaderMaterial)
{

}

void MaterialBase::Update(RE::BSShaderMaterial* shaderMaterial)
{
	{
		std::scoped_lock lock(m_UpdateMutex);

		const auto& frameIndex = Renderer::GetSingleton()->GetFrameIndex();
		if (m_LastUpdate == frameIndex)
			return;

		m_LastUpdate = frameIndex;
	}

	UpdateData(shaderMaterial);
	UpdateTextures(shaderMaterial);

	auto manager = m_Manager.lock();
	if (!manager) {
		logger::error("Missing material manager during material update");
		return;
	}

	manager->Update(this);
}

#if defined(FALLOUT4)
void MaterialBase::RefreshTextures(RE::BSShaderMaterial* shaderMaterial)
{
	const uint64_t frameIndex = Renderer::GetSingleton()->GetFrameIndex();
	if (m_LastTextureRefresh.load(std::memory_order_relaxed) == frameIndex)
		return;

	// One of the meshes sharing this material does the work.
	std::scoped_lock lock(m_UpdateMutex);
	if (m_LastTextureRefresh.load(std::memory_order_relaxed) == frameIndex)
		return;

	m_LastTextureRefresh.store(frameIndex, std::memory_order_relaxed);

	UpdateTextures(shaderMaterial);

	// Write skips unchanged data, so a refresh that changed nothing uploads nothing.
	auto manager = m_Manager.lock();
	if (!manager) {
		logger::error("Missing material manager during material texture refresh");
		return;
	}

	manager->Update(this);
}
#endif