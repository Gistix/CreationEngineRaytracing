#if defined(FALLOUT4)

#include "Core/Material/Fallout4/LightingMaterial.h"
#include "Renderer.h"
#include "RE/B/BSLightingShaderMaterialBase.h"

LightingMaterial::LightingMaterial(RE::BSShaderMaterial* shaderMaterial, uint64_t offset)
{
	Initialize(shaderMaterial, offset);
	m_Data = eastl::make_unique<LightingMaterialData>();
	UpdateData(shaderMaterial);
	UpdateTextures(shaderMaterial);
}

void LightingMaterial::UpdateData(RE::BSShaderMaterial* shaderMaterial)
{
	MaterialBase::UpdateData(shaderMaterial);
	auto* lighting = static_cast<RE::BSLightingShaderMaterialBase*>(shaderMaterial);
	auto* data = reinterpret_cast<Data*>(m_Data.get());
	data->SpecularColor = { lighting->specularColor.r, lighting->specularColor.g, lighting->specularColor.b };
	data->MaterialAlpha = lighting->materialAlpha;
	data->RefractionPower = lighting->refractionPower;
	data->Smoothness = lighting->smoothness;
	data->SpecularColorScale = lighting->specularColorScale;
	data->FresnelPower = lighting->fresnelPower;
	data->WetnessControl_SpecScale = lighting->wetnessControl_SpecScale;
	data->WetnessControl_SpecPowerScale = lighting->wetnessControl_SpecPowerScale;
	data->WetnessControl_SpecMin = lighting->wetnessControl_SpecMin;
	data->WetnessControl_EnvMapScale = lighting->wetnessControl_EnvMapScale;
	data->WetnessControl_FresnelPower = lighting->wetnessControl_FresnelPower;
	data->WetnessControl_Metalness = lighting->wetnessControl_Metalness;
	data->SubSurfaceLightRolloff = lighting->subSurfaceLightRolloff;
	data->RimLightPower = lighting->rimLightPower;
	data->BackLightPower = lighting->backLightPower;
	data->LookupScale = lighting->lookupScale;
}

void LightingMaterial::UpdateTextures(RE::BSShaderMaterial* shaderMaterial)
{
	auto* lighting = static_cast<RE::BSLightingShaderMaterialBase*>(shaderMaterial);
	auto* renderer = Renderer::GetSingleton();
	auto* data = reinterpret_cast<Data*>(m_Data.get());

	if (m_DiffuseTexture.Update(this, lighting->diffuseTexture.get(), renderer->GetGrayTextureDescriptor())) {
		data->DiffuseTexture = m_DiffuseTexture.texture.GetDescriptorIndex();
		data->TexLODBias = m_DiffuseTexture.texture.GetLODBias();
	}

	if (m_NormalTexture.Update(this, lighting->normalTexture.get(), renderer->GetNormalTextureDescriptor()))
		data->NormalTexture = m_NormalTexture.texture.GetDescriptorIndex();

	if (m_RimSoftLightingTexture.Update(this, lighting->rimSoftLightingTexture.get(), renderer->GetBlackTextureDescriptor()))
		data->RimSoftLightingTexture = m_RimSoftLightingTexture.texture.GetDescriptorIndex();

	auto* specMask = lighting->smoothnessSpecMaskTexture.get();
	if (m_SmoothnessSpecMaskTexture.Update(this, specMask, renderer->GetBlackTextureDescriptor())) {
		// The engine binds its white default when a material has no spec map (land LOD, for one). Its blue
		// channel would read as fully metallic (see the metallic-from-specMask.z path), turning the albedo into
		// the specular color; use spec and smoothness 1 with metallic 0 instead.
		const bool isEngineWhite = specMask && specMask == Util::Adapter::GetGraphicsState().defaultTextureWhite.get();
		data->SmoothnessSpecMaskTexture = isEngineWhite ?
			static_cast<uint16_t>(renderer->GetSpecMaskTextureDescriptor()->Get()) :
			m_SmoothnessSpecMaskTexture.texture.GetDescriptorIndex();
	}

	if (m_LookupTexture.Update(this, lighting->lookupTexture.get(), renderer->GetBlackTextureDescriptor()))
		data->LookupTexture = m_LookupTexture.texture.GetDescriptorIndex();
}

#endif
