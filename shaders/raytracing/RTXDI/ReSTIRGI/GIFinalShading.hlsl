// ReSTIR GI Final Shading Compute Shader
// Shades the final GI reservoir and adds the result to the path tracer's output.

#include "raytracing/RTXDI/RtxdiApplicationBridge.hlsli"

#if defined(NRD)
#   include "include/NRD.hlsli"
#endif

#include "raytracing/RTXDI/AddRadiance.hlsli"

static const float kMaxBrdfValue = 1e4;
static const float kMISRoughness = 0.2;

// Decorrelates alpha testing from the path tracer's, which uses the plain frame index
static const uint kSeedSalt = 0x2545F491u;

float GetMISWeight(float3 roughBrdf, float3 trueBrdf)
{
    roughBrdf = clamp(roughBrdf, 1e-4, kMaxBrdfValue);
    trueBrdf = clamp(trueBrdf, 0, kMaxBrdfValue);
    const float initWeight = saturate(Color::RGBToLuminance(trueBrdf) / Color::RGBToLuminance(trueBrdf + roughBrdf));
    return initWeight * initWeight * initWeight;
}

WAVE_SIZE(32)
[numthreads(8, 8, 1)]
void Main(uint2 idx : SV_DispatchThreadID)
{
    const RTXDI_GIParameters giParams = ReSTIRGI.giParams;

    // Empty when out of bounds
    const RAB_Surface rab = RAB_GetGBufferSurface(idx, false);
    if (!RAB_IsSurfaceValid(rab))
        return;

    const bool finalMIS = giParams.finalShadingParams.enableFinalMIS;

    // Reflectance of the mirrors and glass in front of the surface, and its ambient occlusion
    const float4 throughputAO = Throughput[idx];

    float3 diffuse = 0.0f;
    float3 specular = 0.0f;

    const RTXDI_GIReservoir finalReservoir = RTXDI_LoadGIReservoir(
        giParams.reservoirBufferParams,
        idx,
        giParams.bufferIndices.finalShadingInputBufferIndex);

    if (RTXDI_IsValidGIReservoir(finalReservoir) && finalReservoir.weightSum > 0.0f)
    {
        float3 radiance = finalReservoir.radiance * finalReservoir.weightSum;

        if (giParams.finalShadingParams.enableFinalVisibility)
        {
            uint randomSeed = InitRandomSeed(idx, Camera.RenderSize, Camera.FrameIndex ^ kSeedSalt);
            radiance *= GetSampleVisibility(rab, finalReservoir.position, randomSeed);
        }

        const float3 L = normalize(finalReservoir.position - rab.surface.Position);

        float3 finalDiffuse, finalSpecular;
        rab.EvalDiffuseAndSpecular(L, finalDiffuse, finalSpecular);

        if (finalMIS)
            radiance *= 1.0 - GetMISWeight(rab.EvalRoughnessClamp(kMISRoughness, L), finalDiffuse + finalSpecular);

        radiance *= rab.GetAO(throughputAO.a, L);

        diffuse += finalDiffuse * radiance;
        specular += finalSpecular * radiance;
    }

    // Already known to be visible, the path tracer found it from this pixel
    const RTXDI_GIReservoir initialReservoir = LoadInitialReservoir(idx);

    if (finalMIS && RTXDI_IsValidGIReservoir(initialReservoir))
    {
        const float3 L = normalize(initialReservoir.position - rab.surface.Position);

        float3 initialDiffuse, initialSpecular;
        rab.EvalDiffuseAndSpecular(L, initialDiffuse, initialSpecular);

        const float3 radiance = initialReservoir.radiance * initialReservoir.weightSum *
            GetMISWeight(rab.EvalRoughnessClamp(kMISRoughness, L), initialDiffuse + initialSpecular) *
            rab.GetAO(throughputAO.a, L);

        diffuse += initialDiffuse * radiance;
        specular += initialSpecular * radiance;
    }

    if (any((diffuse + specular) > 0.0f))
        AddRadiance(idx, diffuse * throughputAO.rgb, specular * throughputAO.rgb);
}
