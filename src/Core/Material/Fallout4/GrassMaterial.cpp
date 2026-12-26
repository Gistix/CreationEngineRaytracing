#if defined(FALLOUT4)

#include "Core/Material/Fallout4/GrassMaterial.h"

GrassMaterial::GrassMaterial(RE::BSShaderMaterial* shaderMaterial, uint64_t offset)
{
	Initialize(shaderMaterial, offset);
	m_Data = eastl::make_unique<LightingMaterialData>();
	UpdateData(shaderMaterial);
	UpdateTextures(shaderMaterial);
}

void GrassMaterial::UpdateData(RE::BSShaderMaterial* shaderMaterial)
{
	LightingMaterial::UpdateData(shaderMaterial);

	reinterpret_cast<Data*>(m_Data.get())->Type = MaterialBase::Type::Grass;
}

#endif
