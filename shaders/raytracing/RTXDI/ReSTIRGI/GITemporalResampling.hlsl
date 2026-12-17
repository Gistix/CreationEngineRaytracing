// ReSTIR GI Temporal Resampling Compute Shader
// Creates initial GI reservoirs from the path tracer's samples and applies temporal resampling.

#include "raytracing/RTXDI/RtxdiApplicationBridge.hlsli"
#include <Rtxdi/GI/TemporalResampling.hlsli>
#include <Rtxdi/GI/BoilingFilter.hlsli>

WAVE_SIZE(32)
[numthreads(8, 8, 1)]
void Main(uint2 idx : SV_DispatchThreadID, uint2 localIdx : SV_GroupThreadID)
{
    const RTXDI_GIParameters giParams = ReSTIRGI.giParams;
    const RTXDI_RuntimeParameters runtimeParams = ReSTIRGI.runtimeParams;

    // Empty when out of bounds
    const RAB_Surface surface = RAB_GetGBufferSurface(idx, false);

    RTXDI_GIReservoir reservoir = RTXDI_EmptyGIReservoir();

    [branch]
    if (RAB_IsSurfaceValid(surface))
    {
        RTXDI_RandomSamplerState rng = RTXDI_InitRandomSampler(idx, runtimeParams.frameIndex, 0);

        // Jitter max reservoir age to avoid large areas of reservoirs dying at the same time
        RTXDI_GITemporalResamplingParameters tparams = giParams.temporalResamplingParams;
        tparams.maxReservoirAge = uint(float(tparams.maxReservoirAge) * (0.5 + 0.5 * RTXDI_GetNextRandom(rng)));

        reservoir = RTXDI_GITemporalResampling(
            idx,
            surface,
            LoadMotion(idx),
            giParams.bufferIndices.temporalResamplingInputBufferIndex,
            LoadInitialReservoir(idx),
            rng,
            runtimeParams,
            giParams.reservoirBufferParams,
            tparams);
    }

    // Has group barriers, every thread must get here
    if (giParams.boilingFilterParams.enableBoilingFilter)
        RTXDI_GIBoilingFilter(localIdx, giParams.boilingFilterParams.boilingFilterStrength, reservoir);

    if (any(idx >= Camera.RenderSize))
        return;

    RTXDI_StoreGIReservoir(reservoir,
        giParams.reservoirBufferParams,
        idx,
        giParams.bufferIndices.temporalResamplingOutputBufferIndex);
}
