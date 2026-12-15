#if defined(FALLOUT4)

#include "Core/Material/Fallout4/EffectMaterial.h"
#include "Renderer.h"
#include "RE/B/BSEffectShaderMaterial.h"

EffectMaterial::EffectMaterial(RE::BSShaderMaterial* shaderMaterial, uint64_t offset)
{
	Initialize(shaderMaterial, offset);
	m_Data = eastl::make_unique<EffectMaterialData>();
	UpdateData(shaderMaterial);
	UpdateTextures(shaderMaterial);
}

void EffectMaterial::UpdateData(RE::BSShaderMaterial* shaderMaterial)
{
	MaterialBase::UpdateData(shaderMaterial);
	auto* data = reinterpret_cast<Data*>(m_Data.get());
    auto* mat = static_cast<RE::BSEffectShaderMaterial*>(shaderMaterial);
	data->Type = MaterialBase::Type::Effect;
	data->BaseColor = Util::Math::Float4(mat->baseColor); 
	data->BaseColorScale = mat->baseColorScale;
}

void EffectMaterial::UpdateTextures(RE::BSShaderMaterial* shaderMaterial)
{
    auto* renderer = Renderer::GetSingleton();
	auto* data = reinterpret_cast<Data*>(m_Data.get());
    auto* mat = static_cast<RE::BSEffectShaderMaterial*>(shaderMaterial);

	if (m_SourceTexture.Update(this, mat->baseTexture.get(), renderer->GetWhiteTextureDescriptor())) {
		data->SourceTexture = m_SourceTexture.texture.GetDescriptorIndex();
		data->TexLODBias = m_SourceTexture.texture.GetLODBias();
	}

	if (m_EffectTexture.Update(this, mat->greyscaleTexture.get(), renderer->GetWhiteTextureDescriptor()))
		data->EffectTexture = m_EffectTexture.texture.GetDescriptorIndex();

	if (m_NormalTexture.Update(this, mat->normalTexture.get(), renderer->GetNormalTextureDescriptor()))
		data->NormalTexture = m_NormalTexture.texture.GetDescriptorIndex();

	if (m_EnvMaskTexture.Update(this, mat->environmentMaskTexture.get(), renderer->GetBlackTextureDescriptor()))
		data->EnvMaskTexture = m_EnvMaskTexture.texture.GetDescriptorIndex();
}

#endif
