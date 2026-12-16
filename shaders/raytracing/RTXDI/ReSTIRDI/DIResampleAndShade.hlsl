// ReSTIR DI for the point and spot lights of primary hits, in a single pass:
//   1. The path tracer's light candidate seeds the pixel's reservoir.
//   2. It is combined with last frame's reservoirs: the reprojected pixel and its neighbors.
//   3. The selected light is shaded with one alpha tested shadow ray and added to the path tracer's output.

#include "raytracing/RTXDI/ReSTIRDI/Registers.hlsli"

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

#if defined(NRD)
#   include "include/NRD.hlsli"
#endif

#include "raytracing/RTXDI/ReSTIRDI/ApplicationBridge.hlsli"

#include <Rtxdi/DI/SpatioTemporalResampling.hlsli>
#include <Rtxdi/DI/BoilingFilter.hlsli>

// Decorrelates the light area samples from the path tracer's, which use the plain frame index
static const uint kSeedSalt = 0x5BD1E995u;

RTXDI_DIReservoir MakeInitialReservoir(DISurfaceData surfaceData, RAB_Surface surface)
{
    RTXDI_DIReservoir reservoir = RTXDI_EmptyDIReservoir();

    float targetPdf = 0.0f;
    uint lightIndex = 0;

    if (surfaceData.lightIndex != DI_INVALID_LIGHT)
    {
        lightIndex = surfaceData.lightIndex;
        targetPdf = RAB_GetLightSampleTargetPdfForSurface(
            RAB_SamplePolymorphicLight(RAB_LoadLightInfo(lightIndex, false), surface, 0.0f), surface);
    }

    // Streamed even without a light: finding none is a sample too, and M scales the history length
    RTXDI_StreamSample(reservoir, lightIndex, 0.0f, 0.5f, targetPdf, surfaceData.lightWeight);
    RTXDI_FinalizeResampling(reservoir, 1.0f, 1.0f);

    return reservoir;
}

void AddRadiance(uint2 idx, float3 diffuse, float3 specular)
{
    diffuse = select(isfinite(diffuse), diffuse, 0.0f);
    specular = select(isfinite(specular), specular, 0.0f);

#if defined(NRD)
    diffuse /= DiffuseFactor[idx];
    specular /= SpecularFactor[idx];

    // The packing is linear in radiance, the hit distance in alpha is kept
#   if defined(NRD_REBLUR)
    diffuse = _NRD_LinearToYCoCg(diffuse);
    specular = _NRD_LinearToYCoCg(specular);
#   endif
    DiffuseRadiance[idx] += float4(diffuse, 0.0f);
    SpecularRadiance[idx] += float4(specular, 0.0f);
#else
    const float4 color = Output[idx];
    Output[idx] = float4(LLTrueLinearToGamma(LLGammaToTrueLinear(color.rgb) + diffuse + specular), color.a);
#endif
}

WAVE_SIZE(32)
[numthreads(8, 8, 1)]
void Main(uint2 idx : SV_DispatchThreadID, uint2 localIdx : SV_GroupThreadID)
{
    const bool inBounds = all(idx < Camera.RenderSize);

    DISurfaceData surfaceData = DI_EmptySurface();
    RAB_Surface surface = RAB_EmptySurface();

    const uint surfaceIdx = DI_GetSurfaceIndex(idx, Camera.RenderSize, Camera.FrameIndex, false);

    // Only the depth is written for pixels that don't use ReSTIR DI
    [branch]
    if (inBounds && DISurfaces[surfaceIdx].viewDepth >= 0.0f)
    {
        surfaceData = DISurfaces[surfaceIdx];
        surface = DI_UnpackSurface(surfaceData);
    }

    RTXDI_DIReservoir reservoir = RTXDI_EmptyDIReservoir();

    [branch]
    if (RAB_IsSurfaceValid(surface))
    {
        const RTXDI_DIReservoir initialReservoir = MakeInitialReservoir(surfaceData, surface);

        RTXDI_RandomSamplerState rng = RTXDI_InitRandomSampler(idx, ReSTIRDI.runtimeParams.frameIndex, 1);

        // xy = UV motion, z = linear view depth delta
        const float3 motion = MotionVectors[idx].xyz * float3(Camera.RenderSize, 1.0f);

        int2 temporalPixel;
        RAB_LightSample selectedSample = RAB_EmptyLightSample();

        reservoir = RTXDI_DISpatioTemporalResampling(
            idx,
            surface,
            initialReservoir,
            rng,
            motion,
            ReSTIRDI.prevReservoirIndex,
            ReSTIRDI.runtimeParams,
            ReSTIRDI.reservoirBufferParams,
            ReSTIRDI.resamplingParams,
            temporalPixel,
            selectedSample);
    }

    // Has group barriers, every thread must get here
    if (ReSTIRDI.boilingFilterParams.enableBoilingFilter)
        RTXDI_BoilingFilter(localIdx, ReSTIRDI.boilingFilterParams.boilingFilterStrength, reservoir);

    // Nothing to store either: reservoirs are only read where the surface is valid
    if (!RAB_IsSurfaceValid(surface))
        return;

    if (RTXDI_IsValidDIReservoir(reservoir) && reservoir.weightSum > 0.0f)
    {
        const Light light = RAB_LoadLightInfo(RTXDI_GetDIReservoirLightIndex(reservoir), false);

        uint randomSeed = InitRandomSeed(idx, Camera.RenderSize, Camera.FrameIndex ^ kSeedSalt);

        float3 l;
        float dist;
        float lightSourceAngle = 0.005f;
        const float3 irradiance = EvalPointLight(light, surface.surface.Position, l, dist, lightSourceAngle) * RTXDI_GetDIReservoirInvPdf(reservoir);
        l = SamplePointLightDirection(l, lightSourceAngle, randomSeed);

        float3 diffuse, specular;
        EvalLight(l, surface.type, surface.feature, surface.surface, surface.brdfContext, surface.bsdf, diffuse, specular);
        diffuse *= irradiance;
        specular *= irradiance;

        [branch]
        if (any((diffuse + specular) > MIN_DIFFUSE_SHADOW))
        {
            const float3 visibility = TraceRayShadowFinite(Scene, surface.surface, l, dist, randomSeed);

            if (ReSTIRDI.discardInvisibleSamples && all(visibility <= 0.0f))
            {
                // M is kept, the sample isn't
                reservoir.lightData = 0;
                reservoir.weightSum = 0.0f;
            }

            const float3 throughput = PSD_UnpackColor(surfaceData.throughput) * visibility;
            AddRadiance(idx, diffuse * throughput, specular * throughput);
        }
    }

    RTXDI_StoreDIReservoir(reservoir, ReSTIRDI.reservoirBufferParams, idx, ReSTIRDI.currReservoirIndex);
}
