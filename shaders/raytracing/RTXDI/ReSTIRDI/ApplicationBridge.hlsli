#ifndef RESTIRDI_APPLICATION_BRIDGE_HLSLI
#define RESTIRDI_APPLICATION_BRIDGE_HLSLI

// RTXDI application bridge for ReSTIR DI. Requires Registers.hlsli and Lighting.hlsli.
// Lights are sampled towards their center: the area of a light is only sampled when shading.

#include <Rtxdi/Utils/RandomSamplerState.hlsli>

struct RAB_Surface
{
    Surface surface;
    BRDFContext brdfContext;
    StandardBSDF bsdf;
    uint16_t type;
    uint16_t feature;
    float viewDepth;    // negative = invalid
};

typedef RAB_Surface RAB_Material;
typedef Light RAB_LightInfo;
typedef RTXDI_RandomSamplerState RAB_RandomSamplerState;

struct RAB_LightSample
{
    float3 direction;
    float3 irradiance;
};

RAB_Surface RAB_EmptySurface()
{
    RAB_Surface rab = (RAB_Surface)0;
    rab.surface.Normal = float3(0, 0, 1);
    rab.surface.FaceNormal = float3(0, 0, 1);
    rab.viewDepth = -1.0f;
    return rab;
}

RAB_Surface DI_UnpackSurface(DISurfaceData d)
{
    if (DI_IsEmpty(d))
        return RAB_EmptySurface();

    Surface s = (Surface)0;
    s.Primary       = true;
    s.Position      = d.posW;
    s.Normal        = PSD_UnpackOct(d.packedNormal);
    s.GeomNormal    = PSD_UnpackOct(d.packedGeomNormal);
    s.FaceNormal    = PSD_UnpackOct(d.packedFaceNormal);
    s.DiffuseAlbedo = PSD_UnpackColor(d.diffuseAlbedo);
    s.F0            = PSD_UnpackColor(d.specularF0);
    s.Roughness     = f16tof32(d.roughMetallic & 0xFFFF);
    s.Metallic      = f16tof32(d.roughMetallic >> 16);
    s.AO            = 1.0f;
    s.IOR           = 1.5f; // Only used by transmission, which ReSTIR DI doesn't handle
    s.CoatColor     = 1.0f;
    s.PositionError = CalculatePositionError(d.posW);

    // The supported lobes are isotropic, any tangent frame works
    s.Tangent       = perp_stark(s.Normal);
    s.Bitangent     = cross(s.Normal, s.Tangent);

    RAB_Surface rab;
    rab.surface     = s;
    rab.brdfContext = BRDFContext::make(s, PSD_UnpackOct(d.packedViewDir));
    rab.bsdf        = StandardBSDF::make(s, s.Normal, rab.brdfContext.ViewDirection, true);
    rab.type        = (uint16_t)(d.material >> 16);
    rab.feature     = (uint16_t)(d.material & 0xFFFF);
    rab.viewDepth   = d.viewDepth;
    return rab;
}

RAB_Surface RAB_GetGBufferSurface(int2 pixelPosition, bool previousFrame)
{
    if (any(pixelPosition < 0) || any(pixelPosition >= int2(Camera.RenderSize)))
        return RAB_EmptySurface();

    return DI_UnpackSurface(DISurfaces[DI_GetSurfaceIndex(pixelPosition, Camera.RenderSize, Camera.FrameIndex, previousFrame)]);
}

bool RAB_IsSurfaceValid(RAB_Surface rab)
{
    return rab.viewDepth >= 0.0f;
}

float RAB_GetSurfaceLinearDepth(RAB_Surface rab)
{
    return rab.viewDepth;
}

float3 RAB_GetSurfaceNormal(RAB_Surface rab)
{
    return rab.surface.Normal;
}

float3 RAB_GetSurfaceWorldPos(RAB_Surface rab)
{
    return rab.surface.Position;
}

RAB_Material RAB_GetMaterial(RAB_Surface rab)
{
    return rab;
}

// Same thresholds as ReSTIR GI
bool RAB_AreMaterialsSimilar(RAB_Material a, RAB_Material b)
{
    return abs(a.surface.Roughness - b.surface.Roughness) <= 0.5f &&
           abs(Luminance(a.surface.F0) - Luminance(b.surface.F0)) <= 0.25f &&
           abs(Luminance(a.surface.DiffuseAlbedo) - Luminance(b.surface.DiffuseAlbedo)) <= 0.25f;
}

int2 RAB_ClampSamplePositionIntoView(int2 pixelPosition, bool previousFrame)
{
    return clamp(pixelPosition, int2(0, 0), int2(Camera.RenderSize) - 1);
}

// Returns -1 when the light doesn't exist in the other frame
int RAB_TranslateLightIndex(uint lightIndex, bool currentToPrevious)
{
    if (lightIndex >= Raytracing.NumLights && currentToPrevious)
        return -1;

    const uint2 remap = LightRemap[lightIndex];
    return int(currentToPrevious ? remap.y : remap.x);
}

// Last frame's indices load the current state of that light, the previous light buffer isn't kept
RAB_LightInfo RAB_LoadLightInfo(uint lightIndex, bool previousFrame)
{
    if (previousFrame)
        lightIndex = LightRemap[lightIndex].x;

    if (lightIndex >= Raytracing.NumLights)
        return (RAB_LightInfo)0;

    return Lights[lightIndex];
}

RAB_LightSample RAB_EmptyLightSample()
{
    return (RAB_LightSample)0;
}

RAB_LightSample RAB_SamplePolymorphicLight(RAB_LightInfo light, RAB_Surface rab, float2 uv)
{
    RAB_LightSample lightSample = RAB_EmptyLightSample();

    // Lights that were turned off keep their index
    if ((light.Flags & LightFlags::Active) == 0)
        return lightSample;

    float dist;
    float lightSourceAngle = 0.0f;
    lightSample.irradiance = EvalPointLight(light, rab.surface.Position, lightSample.direction, dist, lightSourceAngle);
    return lightSample;
}

// Luminance of the unshadowed reflected light
float RAB_GetLightSampleTargetPdfForSurface(RAB_LightSample lightSample, RAB_Surface rab)
{
    if (!RAB_IsSurfaceValid(rab) || all(lightSample.irradiance <= 0.0f))
        return 0.0f;

    const float3 reflected = EvalLight(lightSample.direction, rab.type, rab.feature, rab.surface, rab.brdfContext, rab.bsdf) * lightSample.irradiance;
    const float targetPdf = Luminance(reflected);

    return (isnan(targetPdf) || isinf(targetPdf)) ? 0.0f : max(targetPdf, 0.0f);
}

#endif // RESTIRDI_APPLICATION_BRIDGE_HLSLI
