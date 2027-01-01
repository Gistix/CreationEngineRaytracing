#pragma once

#include <cstdint>

// Parameters of a True PBR material. The host mirrors this layout; append new fields at the end.
struct PBRMaterialInfo
{
	// Set by the caller; the provider writes only the fields that fit
	uint32_t size = sizeof(PBRMaterialInfo);
	float roughnessScale = 1.0f;
	float specularLevel = 0.04f;
};

// Returns false when the layer of the game material (a BSShaderMaterial) is not PBR. Objects use layer 0.
// Called from worker threads with the material lock held, so it must not call back into this API.
using PBRMaterialProvider = bool (*)(const void* material, uint32_t layer, PBRMaterialInfo* info);
