#ifndef FACEGEN_TINT_MATERIAL_DATA_HLSL
#define FACEGEN_TINT_MATERIAL_DATA_HLSL

#include "interop/Interop.h"
#include "interop/Material/Fallout4/LightingMaterialData.hlsli"

INTEROP_STRUCT(FacegenTintMaterialDataExtra, 4)
{
    half3 TintColor;   // gamma
    half TintWeight;
};
VALIDATE_ALIGNMENT(FacegenTintMaterialDataExtra, 4);

INTEROP_STRUCT(FacegenTintMaterialData : LightingMaterialData, 4)
{
    half3 TintColor;   // gamma
    half TintWeight;
};
VALIDATE_ALIGNMENT(FacegenTintMaterialData, 4);
VALIDATE_SIZE(FacegenTintMaterialData, sizeof(LightingMaterialData) + sizeof(FacegenTintMaterialDataExtra));

#endif // FACEGEN_TINT_MATERIAL_DATA_HLSL

