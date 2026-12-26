#ifndef SKY_GUIDES_HLSLI
#define SKY_GUIDES_HLSLI

#include "include/NRD.hlsli"

static const float kEnvironmentMapSceneDistance = 50000.0f;

#if defined(DLSS_RR)
// Values the DLSS-RR integration guide recommends for sky pixels
void WriteSkyGuides(uint2 idx)
{
    DiffuseAlbedo[idx] = float3(0.5f, 0.5f, 0.5f);
    SpecularAlbedo[idx] = float3(0.0f, 0.0f, 0.0f);
    SpecularHitDistance[idx] = NRD_FP16_MAX;
}
#endif

#endif // SKY_GUIDES_HLSLI
