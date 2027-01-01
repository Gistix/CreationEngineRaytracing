#if defined(FALLOUT4)

#include "Core/Material/Fallout4/PBRMaterial.h"
#include "Renderer.h"
#include "RE/B/BSLightingShaderMaterialGlowmap.h"

PBRMaterial::PBRMaterial(RE::BSShaderMaterial* shaderMaterial, uint64_t offset, const PBRMaterialInfo& info)
	: m_Info(info)
{
	Initialize(shaderMaterial, offset);
	m_Data = eastl::make_unique<PBRMaterialData>();
	UpdateData(shaderMaterial);
	UpdateTextures(shaderMaterial);
}

size_t PBRMaterial::GetDataSize()
{
	return sizeof(Data);
}

void PBRMaterial::UpdateData(RE::BSShaderMaterial* shaderMaterial)
{
	LightingMaterial::UpdateData(shaderMaterial);

	auto* data = reinterpret_cast<Data*>(m_Data.get());
	data->Type = MaterialBase::Type::TruePBR;

	// Other features would read their own data past the lighting block; the glow texture shares the emissive offset
	if (shaderMaterial->GetFeature() != RE::BSShaderMaterial::Feature::kGlowmap)
		data->Feature = static_cast<uint16_t>(RE::BSShaderMaterial::Feature::kDefault);

	data->RoughnessScale = m_Info.roughnessScale;
	data->SpecularLevel = m_Info.specularLevel;
}

void PBRMaterial::UpdateTextures(RE::BSShaderMaterial* shaderMaterial)
{
	LightingMaterial::UpdateTextures(shaderMaterial);

	auto* renderer = Renderer::GetSingleton();
	auto* data = reinterpret_cast<Data*>(m_Data.get());

	// The host puts the RMAOS map in the smoothness/spec slot; the engine binds its white default when the file is missing
	auto* rmaos = static_cast<RE::BSLightingShaderMaterialBase*>(shaderMaterial)->smoothnessSpecMaskTexture.get();
	if (rmaos == Util::Adapter::GetGraphicsState().defaultTextureWhite.get())
		rmaos = nullptr;

	// Written every time: the base class fills this field with its own default
	m_RMAOSTexture.Update(this, rmaos, renderer->GetRMAOSTextureDescriptor());
	data->SmoothnessSpecMaskTexture = rmaos ?
		m_RMAOSTexture.texture.GetDescriptorIndex() :
		static_cast<uint16_t>(renderer->GetRMAOSTextureDescriptor()->Get());

	// Only the glowmap class has an emissive texture
	RE::NiTexture* emissive = nullptr;
	if (shaderMaterial->GetFeature() == RE::BSShaderMaterial::Feature::kGlowmap)
		emissive = static_cast<RE::BSLightingShaderMaterialGlowmap*>(shaderMaterial)->glowTexture.get();

	m_EmissiveTexture.Update(this, emissive, renderer->GetBlackTextureDescriptor());
	data->EmissiveTexture = emissive ?
		m_EmissiveTexture.texture.GetDescriptorIndex() :
		static_cast<uint16_t>(renderer->GetBlackTextureDescriptor()->Get());
}

#endif
