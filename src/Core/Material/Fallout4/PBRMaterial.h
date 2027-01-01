#pragma once

#include "Core/Material/Fallout4/LightingMaterial.h"
#include "interop/Material/Fallout4/PBRMaterialData.hlsli"
#include "Types/PBRMaterialInfo.h"

// A vanilla lighting material the host tagged as True PBR
struct PBRMaterial : public LightingMaterial
{
	using Data = PBRMaterialData;

	PBRMaterial(RE::BSShaderMaterial* shaderMaterial, uint64_t offset, const PBRMaterialInfo& info);

	void UpdateData(RE::BSShaderMaterial* shaderMaterial) override;

	void UpdateTextures(RE::BSShaderMaterial* shaderMaterial) override;

	size_t GetDataSize() override;

	PBRMaterialInfo m_Info;
	MaterialTexture m_RMAOSTexture;
	MaterialTexture m_EmissiveTexture;
};
