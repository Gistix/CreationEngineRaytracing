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
	m_ManagerRaw = managerPtr.get();
}

void MaterialBase::UpdateData(RE::BSShaderMaterial* shaderMaterial)
{
	auto data = m_Data.get();

	data->Type = Type::Lighting;
	data->Feature = m_FeatureOverride != NO_FEATURE_OVERRIDE ? m_FeatureOverride : static_cast<uint16_t>(shaderMaterial->GetFeature());

	data->TexCoordOffset = Util::Math::Float2(shaderMaterial->texCoordOffset[0]);
	data->TexCoordScale = Util::Math::Float2(shaderMaterial->texCoordScale[0]);

	// TexLODBias is owned by UpdateTextures, which only writes it when the base texture changes.
}

void MaterialBase::UpdateTextures([[ maybe_unused ]] RE::BSShaderMaterial* shaderMaterial)
{

}

void MaterialBase::Update(RE::BSShaderMaterial* shaderMaterial)
{
	// Checked by every mesh every frame; most materials stop here
	// Water animates its normals: data and textures every frame
	const bool isWater = m_SourceType == RE::BSShaderMaterial::Type::kWater;

	// The game animates UVs in place (Fallout 4 eye look, scrolling materials) without any signal
	const auto texCoordOffset = shaderMaterial->texCoordOffset[0];
	const auto texCoordScale = shaderMaterial->texCoordScale[0];
	const bool texCoordChanged =
		!Util::Math::TexCoordEqual(texCoordOffset, m_TexCoordOffset.load(std::memory_order_relaxed)) ||
		!Util::Math::TexCoordEqual(texCoordScale, m_TexCoordScale.load(std::memory_order_relaxed));

	const bool texturesDirty = m_TexturesDirty.load(std::memory_order_relaxed);
	if (!isWater && !texturesDirty && !texCoordChanged)
		return;

	// One of the meshes sharing this material does the work; the others skip it for this frame.
	const uint64_t frameIndex = Renderer::GetSingleton()->GetFrameIndex();
	uint64_t lastUpdate = m_LastUpdate.load(std::memory_order_relaxed);
	if (lastUpdate == frameIndex || !m_LastUpdate.compare_exchange_strong(lastUpdate, frameIndex, std::memory_order_relaxed))
		return;

	if (isWater)
		UpdateData(shaderMaterial);

	if (texCoordChanged) {
		m_Data->TexCoordOffset = Util::Math::Float2(texCoordOffset);
		m_Data->TexCoordScale = Util::Math::Float2(texCoordScale);
		m_TexCoordOffset.store(texCoordOffset, std::memory_order_relaxed);
		m_TexCoordScale.store(texCoordScale, std::memory_order_relaxed);
	}

	if (isWater || texturesDirty) {
		// Cleared first (exchange, not store), so a signal during the read is not lost
		m_TexturesDirty.exchange(false, std::memory_order_seq_cst);
		UpdateTextures(shaderMaterial);
	}

	// Write skips unchanged data, so an update that changed nothing uploads nothing.
	auto* manager = m_ManagerRaw;
	if (!manager) {
		logger::error("Missing material manager during material update");
		return;
	}

	manager->Update(this);
}
