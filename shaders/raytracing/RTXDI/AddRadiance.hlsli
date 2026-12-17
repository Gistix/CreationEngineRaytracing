#ifndef RTXDI_ADD_RADIANCE_HLSLI
#define RTXDI_ADD_RADIANCE_HLSLI

// Adds light resolved by a ReSTIR pass to the path tracer's output, or to the denoiser's inputs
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

#endif // RTXDI_ADD_RADIANCE_HLSLI
