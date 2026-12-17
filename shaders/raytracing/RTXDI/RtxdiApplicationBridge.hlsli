#ifndef RTXDI_APPLICATION_BRIDGE_HLSLI
#define RTXDI_APPLICATION_BRIDGE_HLSLI

// RAB (RTXDI Application Bridge) — follows RTXPT's architecture exactly:
//   Path tracer writes packed Surface data into a ping-pong StructuredBuffer.
//   ReSTIR GI reads it back and reconstructs Surface + BRDFContext for BRDF eval.
//   NO GBuffer reconstruction heuristics.

#include "raytracing/RTXDI/ReSTIRGI/Registers.hlsli"

#include "include/Common.hlsli"
#include "raytracing/include/Common.hlsli"
#include "include/WaveSize.hlsli"
#include "raytracing/include/Payload.hlsli"
#include "raytracing/include/Geometry.hlsli"

#include "raytracing/include/Materials/TexLODHelpers.hlsli"

#include "include/Surface.hlsli"
#include "include/SurfaceMaker.hlsli"

#include "include/Lighting.hlsli"

#include "raytracing/include/Transparency.hlsli"
#include "raytracing/include/Rays.hlsli"

// RTXDI types
#include <Rtxdi/GI/Reservoir.hlsli>
#include <Rtxdi/Utils/RandomSamplerState.hlsli>

// ---------------------------------------------------------------------------
// RAB_Surface — reconstructed from PackedSurfaceData, holds full Surface + BRDFContext.
// Analogous to RTXPT's PathTracerCollectedSurfaceData with Eval() method.
// ---------------------------------------------------------------------------
struct RAB_Surface
{
    Surface surface;
    BRDFContext brdfContext;
    uint materialFeature;
    bool hasSpecularTransmission;
    float viewDepth;

    // Evaluate the default or hair BSDF. Unsupported surfaces opt out of ReSTIR GI before this is used.
    // Hair matches how the path tracer samples it: same argument order, and same denoiser channel.
    void EvalSurface(Surface s, float3 wo, out float3 diffuse, out float3 specular)
    {
        const float3 wi = brdfContext.ViewDirection;
        const float3 wiLocal = s.ToLocal(wi);
        const float3 woLocal = s.ToLocal(wo);

#if HAIR_MODE == HAIR_MODE_CHIANG_BSDF
        if (materialFeature == Feature::kHairTint)
        {
            HairChiangBSDF bsdf = HairChiangBSDF::make(wi, s);
            diffuse = bsdf.Eval(woLocal, wiLocal).rgb;
            specular = 0.0f;
            return;
        }
#elif HAIR_MODE == HAIR_MODE_FARFIELD_BCSDF
        if (materialFeature == Feature::kHairTint)
        {
            HairFarFieldBCSDF bsdf = HairFarFieldBCSDF::make(wi, s);
            diffuse = 0.0f;
            specular = bsdf.Eval(wiLocal, woLocal).rgb;
            return;
        }
#endif
        DefaultBSDF bsdf = DefaultBSDF::make(s.Normal, wi, s, true);
        bsdf.EvalDiffuseAndSpecular(wiLocal, woLocal, diffuse, specular);
    }

    void EvalDiffuseAndSpecular(float3 wo, out float3 diffuse, out float3 specular)
    {
        EvalSurface(surface, wo, diffuse, specular);
    }

    float3 Eval(float3 wo)
    {
        float3 diffuse, specular;
        EvalSurface(surface, wo, diffuse, specular);
        return diffuse + specular;
    }

    // Like the path tracer, light transmitted through hair is not occluded
    float GetAO(float ao, float3 wo)
    {
        return dot(surface.Normal, brdfContext.ViewDirection) * dot(surface.Normal, wo) < 0.0f ? 1.0f : ao;
    }

    // Evaluate BSDF with roughness clamped to a minimum value.
    // Used for roughness-aware MIS weight computation in final shading.
    float3 EvalRoughnessClamp(float minRoughness, float3 wo)
    {
        Surface roughSurface = surface;
        roughSurface.Roughness = max(roughSurface.Roughness, minRoughness);
        float3 diffuse, specular;
        EvalSurface(roughSurface, wo, diffuse, specular);
        return diffuse + specular;
    }
};

static const float RAB_BACKGROUND_DEPTH = 1e4f;

// ---------------------------------------------------------------------------
// Unpack PackedSurfaceData -> full Surface
// ---------------------------------------------------------------------------
Surface PSD_UnpackToSurface(PackedSurfaceData d)
{
    Surface s = (Surface)0;
    s.Primary      = true;
    s.Position     = d.posW;
    s.Normal       = PSD_UnpackOct(d.packedNormal);
    s.Tangent      = PSD_UnpackOct(d.packedTangent);
    s.Bitangent    = PSD_UnpackOct(d.packedBitangent);
    s.GeomNormal   = s.Normal;
    s.GeomTangent  = s.Tangent;
    s.FaceNormal   = PSD_UnpackOct(d.packedFaceNormal);
    s.DiffuseAlbedo = PSD_UnpackColor(d.diffuseAlbedo);
    s.F0           = PSD_UnpackColor(d.specularF0);
    s.Roughness    = f16tof32(d.roughMetallic & 0xFFFF);
    s.Metallic     = f16tof32(d.roughMetallic >> 16);
    s.Albedo       = s.Metallic > 0.5 ? s.F0 : s.DiffuseAlbedo;
#if defined(RASTER)
    s.Alpha        = 1.0;
#endif

    // Compute derived fields
    float maxF0 = max(max(s.F0.r, s.F0.g), s.F0.b);
    s.IOR = (1.0 + sqrt(maxF0)) / max(1.0 - sqrt(maxF0), 1e-5);

    // Defaults for properties not stored
    s.Emissive           = 0;
    s.AO                 = 1.0;
    s.TransmissionColor  = 0;
    s.VolumeAbsorption   = 0;
#if defined(SUBSURFACE_SCATTERING)
    s.SubsurfaceData     = (Subsurface)0;
#endif
    s.DiffTrans          = 0;
    s.SpecTrans          = 0;
    s.IsThinSurface      = false;
    s.CoatColor          = 1;
    s.CoatStrength       = 0;
    s.CoatRoughness      = 0;
    s.CoatF0             = 0.04;
    s.CoatNormal         = s.Normal;
    s.CoatTangent        = s.Tangent;
    s.CoatBitangent      = s.Bitangent;
    s.MipLevel           = 0;
    s.PositionError      = CalculatePositionError(d.posW);

    return s;
}

// ---------------------------------------------------------------------------
// Load packed surface from ping-pong buffer — analogous to RTXPT's getGBufferSurface()
// ---------------------------------------------------------------------------
RAB_Surface LoadSurfaceFromBuffer(uint2 pixelPosition, bool previousFrame)
{
    RAB_Surface rab;

    // Ping-pong: current frame = FrameIndex%2, previous = (FrameIndex+1)%2
    uint plane = previousFrame ? ((Camera.FrameIndex + 1) % 2) : (Camera.FrameIndex % 2);
    uint2 sz = Camera.RenderSize;
    uint linearIdx = plane * (sz.x * sz.y) + pixelPosition.y * sz.x + pixelPosition.x;

    PackedSurfaceData packed = SurfaceDataBuffer[linearIdx];

    if (PSD_IsEmpty(packed))
    {
        rab.surface = (Surface)0;
        rab.surface.Normal = float3(0, 0, 1);
        rab.surface.FaceNormal = float3(0, 0, 1);
        rab.brdfContext = BRDFContext::make(rab.surface, float3(0, 0, 1));
        rab.materialFeature = Feature::kDefault;
        rab.hasSpecularTransmission = false;
        rab.viewDepth = RAB_BACKGROUND_DEPTH;
        return rab;
    }

    rab.surface = PSD_UnpackToSurface(packed);
    float3 viewDir = PSD_UnpackOct(packed.packedViewDir);
    rab.brdfContext = BRDFContext::make(rab.surface, viewDir);
    rab.materialFeature = PSD_GetMaterialFeature(packed);
    rab.hasSpecularTransmission = PSD_SurfaceHasSpecularTransmission(packed);
    rab.viewDepth = packed.viewDepth;

    return rab;
}

// ---------------------------------------------------------------------------
// RAB_Surface construction helpers
// ---------------------------------------------------------------------------
RAB_Surface RAB_EmptySurface()
{
    RAB_Surface rab;
    rab.surface = (Surface)0;
    rab.surface.Normal = float3(0, 0, 1);
    rab.surface.FaceNormal = float3(0, 0, 1);
    rab.brdfContext = BRDFContext::make(rab.surface, float3(0, 0, 1));
    rab.materialFeature = Feature::kDefault;
    rab.hasSpecularTransmission = false;
    rab.viewDepth = RAB_BACKGROUND_DEPTH;
    return rab;
}

bool RAB_IsSurfaceValid(RAB_Surface rab)
{
    return rab.viewDepth < RAB_BACKGROUND_DEPTH;
}

bool RAB_IsHairSurface(RAB_Surface rab)
{
    return rab.materialFeature == Feature::kHairTint;
}

bool RAB_IsUnsupportedGISurface(RAB_Surface rab)
{
    return rab.hasSpecularTransmission;
}

// The path tracer's sample of this pixel. Empty (pdf of zero) samples don't count towards the history.
RTXDI_GIReservoir LoadInitialReservoir(uint2 pixelPosition)
{
    const float4 radiancePdf = SecondaryRadiance[pixelPosition];
    if (radiancePdf.w <= 0.0f)
        return RTXDI_EmptyGIReservoir();

    const float4 positionNormal = SecondaryPositionNormal[pixelPosition];
    return RTXDI_MakeGIReservoir(positionNormal.xyz, PSD_UnpackOct(asuint(positionNormal.w)), radiancePdf.xyz, radiancePdf.w);
}

// xy = motion in pixels, z = linear view depth delta
float3 LoadMotion(uint2 pixelPosition)
{
    return MotionVectors[pixelPosition].xyz * float3(Camera.RenderSize, 1.0f);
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

// ---------------------------------------------------------------------------
// Read surface data from packed buffer — replaces GBuffer reconstruction
// ---------------------------------------------------------------------------
RAB_Surface RAB_GetGBufferSurface(uint2 pixelPosition, bool previousFrame)
{
    if (any(pixelPosition >= Camera.RenderSize))
        return RAB_EmptySurface();

    return LoadSurfaceFromBuffer(pixelPosition, previousFrame);
}

// ---------------------------------------------------------------------------
// RAB_Material and similarity check (following RTXPT thresholds)
// ---------------------------------------------------------------------------
typedef RAB_Surface RAB_Material;

RAB_Material RAB_GetMaterial(RAB_Surface rab)
{
    return rab;
}

bool RAB_AreMaterialsSimilar(RAB_Material a, RAB_Material b)
{
    // Hair only reuses from hair
    if (RAB_IsHairSurface(a) != RAB_IsHairSurface(b) || a.hasSpecularTransmission || b.hasSpecularTransmission)
        return false;

    if (abs(a.surface.Roughness - b.surface.Roughness) > 0.5)
        return false;

    float reflA = Color::RGBToLuminance(a.surface.F0);
    float reflB = Color::RGBToLuminance(b.surface.F0);
    if (abs(reflA - reflB) > 0.25)
        return false;

    float albedoA = Color::RGBToLuminance(a.surface.DiffuseAlbedo);
    float albedoB = Color::RGBToLuminance(b.surface.DiffuseAlbedo);
    if (abs(albedoA - albedoB) > 0.25)
        return false;

    return true;
}

// ---------------------------------------------------------------------------
// Target PDF through BSDF evaluation — following RTXPT exactly:
//   float3 reflectedRadiance = surface.Eval(L).rgb * sampleRadiance;
//   return Luminance(reflectedRadiance);
// ---------------------------------------------------------------------------
float RAB_GetGISampleTargetPdfForSurface(float3 samplePosition, float3 sampleRadiance, RAB_Surface rab)
{
    if (RAB_IsUnsupportedGISurface(rab))
        return 0.0;

    float3 L = normalize(samplePosition - rab.surface.Position);

    float3 reflectedRadiance = rab.Eval(L) * sampleRadiance;

    return max(0, Color::RGBToLuminance(reflectedRadiance));
}

// ---------------------------------------------------------------------------
// Jacobian validation (following RTXPT: reject > 10 or < 1/10, clamp to 3).
// Unlike RTXPT there is no lower clamp: it adds energy on every reuse, which builds up to fireflies.
// ---------------------------------------------------------------------------
bool RAB_ValidateGISampleWithJacobian(inout float jacobian)
{
    if (jacobian > 10.0 || jacobian < 1.0 / 10.0)
        return false;

    jacobian = min(jacobian, 3.0);
    return true;
}

// ---------------------------------------------------------------------------
// Visibility between a surface and a sample, alpha tested like the path tracer's shadow rays
// ---------------------------------------------------------------------------
float3 GetSampleVisibility(RAB_Surface rab, float3 samplePosition, inout uint randomSeed)
{
    const bool behindSurface = dot(samplePosition - rab.surface.Position, rab.surface.FaceNormal) < 0.0f;
    const float3 origin = OffsetRay(rab.surface.Position, rab.surface.FaceNormal, rab.surface.PositionError, behindSurface);

    const float3 toSample = samplePosition - origin;
    const float dist = length(toSample);

    // Stop short of the sample's own surface. World positions are only precise to about a hundredth of a unit.
    const float tmax = dist - max(dist * 0.002f, 0.05f);
    if (tmax <= 0.0f)
        return 1.0f;

    return TraceRayShadowFromPoint(Scene, origin, toSample / dist, 0.0f, tmax, RAY_FLAG_NONE, randomSeed);
}

bool RAB_GetConservativeVisibility(RAB_Surface rab, float3 samplePosition)
{
    uint randomSeed = asuint(samplePosition.x) ^ reversebits(asuint(samplePosition.y)) ^ Camera.FrameIndex;
    return any(GetSampleVisibility(rab, samplePosition, randomSeed) > 0.0f);
}

bool RAB_GetTemporalConservativeVisibility(RAB_Surface surface, RAB_Surface temporalSurface, float3 samplePosition)
{
    return RAB_GetConservativeVisibility(surface, samplePosition);
}

// ---------------------------------------------------------------------------
// Viewport clamping and random sampler alias
// ---------------------------------------------------------------------------
int2 RAB_ClampSamplePositionIntoView(int2 pixelPosition, bool previousFrame)
{
    return clamp(pixelPosition, int2(0, 0), int2(Camera.RenderSize) - int2(1, 1));
}

typedef RTXDI_RandomSamplerState RAB_RandomSamplerState;

#endif // RTXDI_APPLICATION_BRIDGE_HLSLI
