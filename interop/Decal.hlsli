#ifndef DECAL_HLSL
#define DECAL_HLSL

#include "Interop.h"

// Deferred decal, a projected box. Indexed by the instance ID of its box in the scene TLAS.
INTEROP_DATA_STRUCT(Decal, 4)
{
	float3 Normal;      // World space, out of the surface it is projected on
	float Opacity;
	float3 Tangent;     // World space, along +U
	float LODConstant;  // Texel density term of the ray cone LOD
	float3 Bitangent;   // World space, along +V
	float UVScale;
	float2 UVOffset;
	uint16_t DiffuseTexture;
	uint16_t NormalTexture;
	uint16_t SmoothnessSpecMaskTexture;
	uint16_t Pad;
};
VALIDATE_TRIVIAL(DecalData);
VALIDATE_ALIGNMENT(DecalData, 4);
VALIDATE_SIZE(DecalData, 64);

#endif // DECAL_HLSL
