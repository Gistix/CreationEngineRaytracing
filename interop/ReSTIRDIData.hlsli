#ifndef RESTIRDIDATA_HLSLI
#define RESTIRDIDATA_HLSLI

#include "Rtxdi/DI/ReSTIRDIParameters.h"
#include "Rtxdi/RtxdiParameters.h"

// ReSTIR DI constant buffer, uses the native RTXDI parameter types
struct ReSTIRDIData
{
    RTXDI_ReservoirBufferParameters reservoirBufferParams;
    RTXDI_RuntimeParameters runtimeParams;
    RTXDI_BoilingFilterParameters boilingFilterParams;
    RTXDI_DISpatioTemporalResamplingParameters resamplingParams;

    uint32_t prevReservoirIndex;      // Reservoir array written last frame
    uint32_t currReservoirIndex;      // Reservoir array written this frame
    uint32_t discardInvisibleSamples;
    uint32_t pad;
};

#endif // RESTIRDIDATA_HLSLI
