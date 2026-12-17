// ReSTIR GI Spatial Resampling Compute Shader
// Combines GI reservoirs from spatially neighboring pixels.

#include "raytracing/RTXDI/RtxdiApplicationBridge.hlsli"
#include <Rtxdi/GI/SpatialResampling.hlsli>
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
        // Output of the temporal pass
        const RTXDI_GIReservoir inputReservoir = RTXDI_LoadGIReservoir(
            giParams.reservoirBufferParams,
            idx,
            giParams.bufferIndices.spatialResamplingInputBufferIndex);

        // pass=1 for a different sequence than temporal
        RTXDI_RandomSamplerState rng = RTXDI_InitRandomSampler(idx, runtimeParams.frameIndex, 1);

        reservoir = RTXDI_GISpatialResampling(
            idx,
            surface,
            giParams.bufferIndices.spatialResamplingInputBufferIndex,
            inputReservoir,
            rng,
            runtimeParams,
            giParams.reservoirBufferParams,
            giParams.spatialResamplingParams);
    }

    // Also filtered by the temporal pass, this catches the outliers made by spatial reuse
    // before they are shaded and become history. Has group barriers, every thread must get here.
    if (giParams.boilingFilterParams.enableBoilingFilter)
        RTXDI_GIBoilingFilter(localIdx, giParams.boilingFilterParams.boilingFilterStrength, reservoir);

    if (any(idx >= Camera.RenderSize))
        return;

    RTXDI_StoreGIReservoir(reservoir,
        giParams.reservoirBufferParams,
        idx,
        giParams.bufferIndices.spatialResamplingOutputBufferIndex);
}
