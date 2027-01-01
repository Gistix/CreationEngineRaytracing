#ifndef PBR_MATERIAL_DATA_HLSL
#define PBR_MATERIAL_DATA_HLSL

#include "interop/Interop.h"
#include "interop/Material/Fallout4/LightingMaterialData.hlsli"

// True PBR. SmoothnessSpecMaskTexture holds the RMAOS map: roughness, metallic, ambient occlusion, specular.

INTEROP_STRUCT(PBRMaterialDataExtra, 4)
{
    uint16_t EmissiveTexture;
    half RoughnessScale;
    half SpecularLevel;
    half Pad;
};
VALIDATE_ALIGNMENT(PBRMaterialDataExtra, 4);

INTEROP_STRUCT(PBRMaterialData : LightingMaterialData, 4)
{
    uint16_t EmissiveTexture;
    half RoughnessScale;
    half SpecularLevel;
    half Pad;
};
VALIDATE_ALIGNMENT(PBRMaterialData, 4);
VALIDATE_SIZE(PBRMaterialData, sizeof(LightingMaterialData) + sizeof(PBRMaterialDataExtra));

#endif // PBR_MATERIAL_DATA_HLSL
