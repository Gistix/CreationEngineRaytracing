#if !(defined(SHARC) && SHARC_UPDATE) && DEBUG_TRACE_HEATMAP
#   ifndef NV_HLSL_EXTNS_INCLUDED
#       define NV_HLSL_EXTNS_INCLUDED 1
#       define NV_SHADER_EXTN_SLOT u127
#       define NV_SHADER_EXTN_REGISTER_SPACE space0
#       include "include/nvapi/nvHLSLExtns.h"
#   endif

#   include "include/nvapi/Profiling.hlsli"
#endif

#include "raytracing/Pathtracing/Registers.hlsli"

#include "include/Common.hlsli"
#include "raytracing/include/Common.hlsli"
#include "include/WaveSize.hlsli"
#include "raytracing/include/Payload.hlsli"
#include "raytracing/include/Geometry.hlsli"

#include "raytracing/include/Materials/TexLODHelpers.hlsli"

#include "include/Surface.hlsli"
#include "include/SurfaceMaker.hlsli"

#include "include/Lighting.hlsli"

#if defined(SUBSURFACE_SCATTERING)
#include "raytracing/include/SubsurfaceLighting.hlsli"
#endif

#include "raytracing/include/Transparency.hlsli"

#include "Raytracing/Include/SHARC/Sharc.hlsli"
#include "Raytracing/Include/SHARC/SHaRCHelper.hlsli"

#if defined(GROUP_TILING)
#   define DXC_STATIC_DISPATCH_GRID_DIM 1
#   include "include/ThreadGroupTilingX.hlsli"
#endif

#include "include/NRD.hlsli"

#include "raytracing/include/SkyGuides.hlsli"
#include "raytracing/include/DeltaSplit.hlsli"

float3 GetUnderwaterAbsorption()
{
#if defined(SKYRIM)
    // Skip the pow/log evaluation entirely on dry land; consumers treat 0 as
    // "no absorption" and additionally gate on Camera.IsUnderwater.
    if (Camera.IsUnderwater == 0)
        return float3(0.0f, 0.0f, 0.0f);

    float3 waterColor = saturate(SRGBColorToLinear(Camera.UnderwaterColor));
    return -log(max(waterColor, 1e-4f)) / 600.0f * Raytracing.WaterAbsorptionScale;
#else
    return 0.0f;
#endif
}

#if defined(RESTIR_GI)
#   define RESTIR_GI_CAPTURE 1
#endif

#if defined(RESTIR_DI) || defined(RESTIR_GI)
// The ReSTIR passes rebuild the surface from packed data, which only covers the base diffuse and specular lobes,
// and hair for ReSTIR GI
bool IsReSTIRSupported(in Surface surface)
{
    bool supported = surface.CoatStrength <= 0.0f &&
        surface.FuzzWeight <= 0.0f &&
        surface.DiffTrans <= 0.0f &&
        surface.SpecTrans <= 0.0f &&
        !any(surface.TransmissionColor > 0.0f);
#   if defined(SUBSURFACE_SCATTERING)
    supported = supported && surface.SubsurfaceData.HasSubsurface == 0;
#   endif
#   if defined(GLINT)
    supported = supported && surface.GlintLogMicrofacetDensity <= 0.0f;
#   endif
    return supported;
}
#endif

#if defined(RESTIR_GI_CAPTURE)
// Sky samples need a position too: far enough that the direction is the same for every pixel reusing it
static const float kGISkyDistance = 1e6f;

// Indirect sample of a pixel: everything the path gathers from its second vertex on
struct GISample
{
    float3 position;
    float3 normal;
    float3 radiance;
    float3 throughput;  // Up to the second vertex, divided out of the radiance
    float pdf;
    bool started;

    // Paths that find nothing still count as samples, leaving them out would brighten the others
    static GISample make(Surface surface)
    {
        GISample s;
        s.position = surface.Position + surface.Normal;
        s.normal = -surface.Normal;
        s.radiance = 0.0f;
        s.throughput = 0.0f;
        s.pdf = 1.0f;
        s.started = false;
        return s;
    }

    void Start(float3 samplePosition, float3 sampleNormal, float3 scatterThroughput, float samplePdf)
    {
        position = samplePosition;
        normal = sampleNormal;
        throughput = scatterThroughput;
        pdf = samplePdf;
        started = true;
    }

    void Add(float3 sampleRadiance, float3 pathThroughput)
    {
        radiance += sampleRadiance * pathThroughput / max(throughput, 1e-10f);
    }
};
#endif

#if defined(RESTIR_DI)
DISurfaceData MakeDISurface(in Surface surface, in BRDFContext brdfContext, in Instance instance, in uint16_t type, in uint16_t feature, in float3 throughput, inout uint randomSeed)
{
    DISurfaceData d;
    d.posW             = surface.Position;
    d.packedNormal     = PSD_PackOct(surface.Normal);
    d.packedGeomNormal = PSD_PackOct(surface.GeomNormal);
    d.packedFaceNormal = PSD_PackOct(surface.FaceNormal);
    d.packedViewDir    = PSD_PackOct(brdfContext.ViewDirection);
    d.diffuseAlbedo    = PSD_PackColor(surface.DiffuseAlbedo);
    d.specularF0       = PSD_PackColor(surface.F0);
    d.roughMetallic    = f32tof16(surface.Roughness) | (f32tof16(surface.Metallic) << 16);
    d.material         = uint(feature) | (uint(type) << 16);
    d.throughput       = PSD_PackColor(throughput);
    d.viewDepth        = ScreenToViewDepth(computeClipDepthCameraRelative(surface.CameraRelativePosition), Camera.CameraData);
    d.pad              = 0;

    const int lightIndex = SelectPointLight(instance.LightData, surface, d.lightWeight, randomSeed);
    d.lightIndex       = lightIndex < 0 ? DI_INVALID_LIGHT : uint(lightIndex);
    return d;
}
#endif

#if USE_RAY_QUERY
WAVE_SIZE(32)
[numthreads(THREAD_GROUP_SIZE, THREAD_GROUP_SIZE, 1)]
#   if defined(GROUP_TILING)
void Main(uint2 GTid : SV_GroupThreadID, uint2 Gid : SV_GroupID)
#   else
void Main(uint2 idx : SV_DispatchThreadID)
#   endif
#else
[shader("raygeneration")]
void Main()
#endif
{
#if USE_RAY_QUERY
    uint2 size = Camera.RenderSize;  
#   if defined(GROUP_TILING)    
    uint2 idx = ThreadGroupTilingX((size + THREAD_GROUP_SIZE - 1) / THREAD_GROUP_SIZE, THREAD_GROUP_SIZE.xx, 32, GTid.xy, Gid.xy);
#   endif
    if (any(idx >= size))
        return;
#else    
    uint2 idx = DispatchRaysIndex().xy;
    uint2 size = DispatchRaysDimensions().xy;
#endif

    float3 underwaterAbsorption = GetUnderwaterAbsorption();

#if defined(SHARC)
    SharcParameters sharcParameters = GetSharcParameters();

#    if SHARC_UPDATE
        uint startIndex = Hash(idx) % 25;

        uint2 blockOrigin = idx * 5;

        uint pixelIndex = (startIndex + Camera.FrameIndex) % 25;

        idx = blockOrigin + uint2(pixelIndex % 5, pixelIndex / 5);

        if (any(idx >= Camera.RenderSize))
            return;

        size = Camera.RenderSize;
#   endif

#endif    

    // ReSTIR GI: empty until a supported surface is hit
#if defined(RESTIR_GI_CAPTURE)
    const uint giSurfaceIdx = (Camera.FrameIndex % 2) * (size.x * size.y) + idx.y * size.x + idx.x;
    SurfaceDataBuffer[giSurfaceIdx].viewDepth = -1.0f;
#endif

#if defined(RESTIR_DI)
    // Same for ReSTIR DI
    const uint diSurfaceIdx = DI_GetSurfaceIndex(idx, size, Camera.FrameIndex, false);
    DISurfaces[diSurfaceIdx].viewDepth = -1.0f;
#endif
    
    RayDesc sourceRay = SetupPrimaryRay(idx, size, Camera);
    
    const float3 sourceDirection = sourceRay.Direction;
    
    uint randomSeed = InitRandomSeed(idx, size, Camera.FrameIndex);
    
#if !(defined(SHARC) && SHARC_UPDATE) && DEBUG_TRACE_HEATMAP       
    uint startTime = NvGetSpecial( NV_SPECIALOP_GLOBAL_TIMER_LO );
#endif
    
    Payload sourcePayload = TraceRayStandard(Scene, sourceRay, randomSeed, true);

#if !(defined(SHARC) && SHARC_UPDATE) && DEBUG_TRACE_HEATMAP       
    uint endTime = NvGetSpecial( NV_SPECIALOP_GLOBAL_TIMER_LO );
    uint deltaTime = timediff(startTime, endTime);
    
    // Scale the time delta value to [0,1]
    static float heatmapScale = 300000.0f; // somewhat arbitrary scaling factor, experiment to find a value that works well in your app 
    float deltaTimeScaled =  clamp( (float)deltaTime / heatmapScale, 0.0f, 1.0f );

    // Compute the heatmap color and write it to the output pixel
    Output[idx] = float4(temperature(deltaTimeScaled), 1.0f);     
    
    return;
 #endif
    
    if (!sourcePayload.Hit())
    {
#if !(defined(SHARC) && SHARC_UPDATE)
        Output[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        
#   if defined(NRD) | defined(DLSS_RR)
        DiffuseAlbedo[idx] = float3(0.0f, 0.0f, 0.0f); 
        
#       if defined(NRD)
#           if defined(NRD_REBLUR)
        DiffuseRadiance[idx] = REBLUR_FrontEnd_PackRadianceAndNormHitDist(0.0f, 0.0f, false);
        SpecularRadiance[idx] = REBLUR_FrontEnd_PackRadianceAndNormHitDist(0.0f, 0.0f, false);          
#           else
        DiffuseRadiance[idx] = RELAX_FrontEnd_PackRadianceAndHitDist(0.0f, 0.0f, false);
        SpecularRadiance[idx] = RELAX_FrontEnd_PackRadianceAndHitDist(0.0f, 0.0f, false);
#           endif
#       else
        WriteSkyGuides(idx);
#       endif              
#   endif       
        
        NormalRoughness[idx] = float4(0.0f, 0.0f, 0.0f, 1.0f);

        float3 skyVirtualPos = sourceDirection * kEnvironmentMapSceneDistance;
        MotionVectors[idx] = computeMotionVectorCameraRelative(
            skyVirtualPos,
            skyVirtualPos + (Camera.Position - Camera.PositionPrev));
        Depth[idx] = 1;  // sky → far plane (standard Z: 0=near, 1=far)    
#   if defined(NRD) 
        ViewDepth[idx] = ScreenToViewDepth(1.0f, Camera.CameraData);
#   endif        
#endif
        return;
    }
          
    RayCone sourceRayCone = RayCone::make(Raytracing.PixelConeSpreadAngle * sourcePayload.hitDistance, Raytracing.PixelConeSpreadAngle);   
    
    float3 sourcePosition = Camera.Position.xyz + sourceDirection * sourcePayload.hitDistance;
    
    Instance sourceInstance;
    LightingMaterialData sourceMaterial;

    Surface sourceSurface = SurfaceMaker::make(sourcePosition, sourcePayload, sourceDirection, sourceRayCone, sourceInstance, sourceMaterial, true);

    // Pass through Effect materials on primary ray: accumulate emissive, don't interact
    float3 primaryEffectEmissive = float3(0, 0, 0);
#if defined(EFFECT_PASSTHROUGH)    
    [loop]
    for (uint effectPrimPass = 0; effectPrimPass < 16 && sourceMaterial.Type == Type::Effect; effectPrimPass++)
    {
        primaryEffectEmissive += sourceSurface.Emissive;

        float3 fn = dot(sourceDirection, sourceSurface.FaceNormal) <= 0.0f ? sourceSurface.FaceNormal : -sourceSurface.FaceNormal;
#if USE_SIA_INTERPOLATION
        sourceRay.Origin = OffsetRaySIA(sourceSurface.Position, fn, sourceSurface.SIAOffset, true);
#else
        sourceRay.Origin = OffsetRay(sourceSurface.Position, fn, sourceSurface.PositionError, true);
#endif
        sourceRay.Direction = sourceDirection;
        sourceRay.TMin = 0.0f;
        sourceRay.TMax = RAY_TMAX;

        sourcePayload = TraceRayStandard(Scene, sourceRay, randomSeed);

        if (!sourcePayload.Hit())
            break;

        sourcePosition = sourceRay.Origin + sourceDirection * sourcePayload.hitDistance;
        sourceRayCone = RayCone::make(Raytracing.PixelConeSpreadAngle * length(sourcePosition - Camera.Position.xyz), Raytracing.PixelConeSpreadAngle);
        sourceSurface = SurfaceMaker::make(sourcePosition, sourcePayload, sourceDirection, sourceRayCone, sourceInstance, sourceMaterial, true);
    }

    // Effect pass-through ended in sky miss
    if (!sourcePayload.Hit())
    {
        float3 skyRadiance = SampleSky(SkyHemisphere, sourceDirection) * Raytracing.Sky + primaryEffectEmissive;
    #if !(defined(SHARC) && SHARC_UPDATE)
        Output[idx] = float4(LLTrueLinearToGamma(skyRadiance), 1.0f);
        NormalRoughness[idx] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        
        float3 skyVirtualPos = sourceDirection * kEnvironmentMapSceneDistance;
        MotionVectors[idx] = computeMotionVectorCameraRelative(
            skyVirtualPos,
            skyVirtualPos + (Camera.Position - Camera.PositionPrev));
        Depth[idx] = 1;
    
#       if defined(NRD) | defined(DLSS_RR)   
        DiffuseAlbedo[idx] = float3(0.0f, 0.0f, 0.0f);
#           if defined(NRD) 
        ViewDepth[idx] = ScreenToViewDepth(1.0f, Camera.CameraData);
#           else
        WriteSkyGuides(idx);
#           endif  
#       endif
    
    #endif
        return;
    }
#endif
    
#if defined(SUBSURFACE_SCATTERING)
    PrepareSubsurfaceSurface(sourceSurface);
#endif

    float primarySceneDistance = length(sourcePosition - Camera.Position.xyz);

    BRDFContext sourceBRDFContext = BRDFContext::make(sourceSurface, -sourceDirection);

    bool sourceIsEnter = dot(sourceSurface.FaceNormal, sourceBRDFContext.ViewDirection) >= 0.0f;
    if (!sourceIsEnter) {
        sourceSurface.FlipNormal();
        sourceBRDFContext.NdotV = saturate(dot(sourceSurface.Normal, sourceBRDFContext.ViewDirection));
    }

    AdjustShadingNormal(sourceSurface, sourceBRDFContext, true, false);    

    StandardBSDF sourceBSDF = StandardBSDF::make(sourceSurface, sourceSurface.Normal, sourceBRDFContext.ViewDirection, sourceIsEnter);
    
 #if !(defined(SHARC) && SHARC_UPDATE)
    // Coat-priority GBuffer: when coat is present, use coat normal/roughness for denoiser;
    // base diffuse is tinted by coat transmission (semi-transparent coat lets base color through).
    const bool useCoat = sourceSurface.CoatStrength > 0;
  
#   if defined(NRD) | defined(DLSS_RR)    
    const float3 coatTint = lerp(float3(1, 1, 1), sourceSurface.CoatColor, sourceSurface.CoatStrength);
    DiffuseAlbedo[idx] = sourceSurface.DiffuseAlbedo * coatTint;
#   endif   
    
#   if defined(DLSS_RR)    
    if (useCoat)
    {
        float coatNdotV = saturate(dot(sourceSurface.CoatNormal, sourceBRDFContext.ViewDirection));
        const float2 envBRDF = BRDF::EnvBRDF(sourceSurface.CoatRoughness, coatNdotV);
        SpecularAlbedo[idx] = float3(sourceSurface.CoatF0 * envBRDF.x + envBRDF.y);
    }
    else
    {
        const float2 envBRDF = BRDF::EnvBRDF(sourceSurface.Roughness, sourceBRDFContext.NdotV);
        SpecularAlbedo[idx] = float3(sourceSurface.F0 * envBRDF.x + envBRDF.y);
    }
#   endif
#if defined(NRD)
    NormalRoughness[idx] = NRD_FrontEnd_PackNormalAndRoughness(
        useCoat ? sourceSurface.CoatNormal : sourceSurface.Normal, 
        useCoat ? sourceSurface.CoatRoughness : sourceSurface.Roughness, 
        0.0f
    );
#else
    NormalRoughness[idx] = float4(
        normalize(useCoat ? sourceSurface.CoatNormal : sourceSurface.Normal), 
        saturate(useCoat ? sourceSurface.CoatRoughness : sourceSurface.Roughness)
    );
#endif

#if defined(NRD)
    float depthVS = 0.0f;
#endif

    MotionVectors[idx] = computeMotionVectorCameraRelative(
        sourceSurface.CameraRelativePosition,
        sourceSurface.PrevCameraRelativePosition);
    
    const float depth = computeClipDepthCameraRelative(sourceSurface.CameraRelativePosition);
    Depth[idx] = depth;
    
#   if defined(NRD) 
    depthVS = ScreenToViewDepth(depth, Camera.CameraData);
    ViewDepth[idx] = depthVS;
#   endif
#endif   
    
    
    float3 primaryEmissive = sourceSurface.Emissive + primaryEffectEmissive;
    float3 direct = primaryEmissive;
    
 #if defined(SHARC) && SHARC_DEBUG
    HashGridParameters gridParameters = GetSharcGridParameters();

    Output[idx] = float4(HashGridDebugColoredHash(sourceSurface.Position, sourceSurface.GeomNormal, gridParameters), 1);
    return;
#endif     
    
    // Point lights of supported primary hits are resolved by the ReSTIR DI pass, which adds them to the output
    bool evalPointLights = true;
#if defined(RESTIR_DI)
    {
        const float3 diThroughput = Camera.IsUnderwater != 0 ? exp(-underwaterAbsorption * sourcePayload.hitDistance) : float3(1.0f, 1.0f, 1.0f);
        const bool diNonDelta = (sourceBSDF.GetLobes(sourceSurface) & (uint)LobeType::NonDelta) != 0;
        // With a single light there is nothing to resample, it's always the one picked
        const bool diManyLights = GetPointLightCount(sourceInstance.LightData) > 1;

        if (diManyLights && diNonDelta && sourceMaterial.Feature != Feature::kHairTint && IsReSTIRSupported(sourceSurface))
        {
            // Instances list every light touching their bounds, most don't reach every pixel
            if (IsAnyPointLightInRange(sourceInstance.LightData, sourceSurface.Position))
                DISurfaces[diSurfaceIdx] = MakeDISurface(sourceSurface, sourceBRDFContext, sourceInstance, sourceMaterial.Type, sourceMaterial.Feature, diThroughput, randomSeed);
            evalPointLights = false;
        }
    }
#endif

    // Indirect lighting of supported surfaces is resolved by the ReSTIR GI pass, which adds it to the output.
#if defined(RESTIR_GI_CAPTURE)
    const bool giSurface = LIGHTING_MODE != LIGHTING_MODE_DIFFUSE && Raytracing.EnableReSTIRGI &&
        (sourceBSDF.GetLobes(sourceSurface) & (uint)LobeType::NonDelta) != 0 &&
        IsReSTIRSupported(sourceSurface);

    if (giSurface)
    {
        // Matches the view depth delta of the motion vectors
        float giDepth = ScreenToViewDepth(computeClipDepthCameraRelative(sourceSurface.CameraRelativePosition), Camera.CameraData);
        float3 giThroughput = Camera.IsUnderwater != 0 ? exp(-underwaterAbsorption * sourcePayload.hitDistance) : float3(1.0f, 1.0f, 1.0f);

        SurfaceDataBuffer[giSurfaceIdx] = PSD_Pack(
            sourceSurface.Position, sourceSurface.Normal, sourceSurface.Tangent, sourceSurface.Bitangent,
            sourceSurface.FaceNormal, sourceBRDFContext.ViewDirection,
            sourceSurface.DiffuseAlbedo, sourceSurface.F0,
            sourceSurface.Roughness, sourceSurface.Metallic,
            sourceMaterial.Feature, false,
            giDepth);
        GIThroughput[idx] = float4(giThroughput, sourceSurface.AO);
    }
#endif

    // Handle direct lighting, with special treatment for delta lobes.
    // For non-delta lobes: standard NEE (EvaluateDirectRadiance) evaluates BSDF at sampled light directions.
    // For delta lobes: EvalDeltaLobeLighting checks if delta reflection/refraction directions fall within
    // each light source's solid angle, providing correct mirror reflections of analytical lights.
#if defined(NRD)
    float3 directDiffuse = 0.0f;
    float3 directSpecular = 0.0f;

    {
        const uint sourceLobes = sourceBSDF.GetLobes(sourceSurface);
        const bool sourceHasNonDeltaLobes = (sourceLobes & (uint)LobeType::NonDelta) != 0;
        const bool sourceHasDeltaLobes = (sourceLobes & (uint)LobeType::Delta) != 0;
        
        if (sourceHasNonDeltaLobes)
        {
#if defined(SUBSURFACE_SCATTERING)
            if (sourceSurface.SubsurfaceData.HasSubsurface != 0) {
                directDiffuse += EvaluateSubsurfaceDiffuseNEE(sourceSurface, sourceInstance, sourcePayload, sourceRayCone, randomSeed, true);
                // Specular uses the standard path with diffuse suppressed
                Surface specSurface = sourceSurface;
                specSurface.DiffuseAlbedo = 0;
                StandardBSDF specBsdf = StandardBSDF::make(specSurface, sourceSurface.Normal, sourceBRDFContext.ViewDirection, true);
                float3 dummyDiff, specDirect;
                EvaluateDirectRadiance(sourceMaterial.Type, sourceMaterial.Feature, specSurface, sourceBRDFContext, sourceInstance, specBsdf, randomSeed, true, dummyDiff, specDirect);
                directSpecular += specDirect;
            }
            else
#endif
                EvaluateDirectRadiance(sourceMaterial.Type, sourceMaterial.Feature, sourceSurface, sourceBRDFContext, sourceInstance, sourceBSDF, randomSeed, true, directDiffuse, directSpecular, evalPointLights);
        }
        
        // Delta lobe lighting: check if delta reflection/refraction directions see any analytical lights.
        // The sun's disk is tiny, so a mirror image of it can exceed what the output holds.
        if (sourceHasDeltaLobes)
        {
            directSpecular += min(EvalDeltaLobeLighting(sourceSurface, sourceBRDFContext, sourceInstance, sourceBSDF, randomSeed, true), NRD_FP16_MAX);
        }
    }
#else
    {
        const uint sourceLobes = sourceBSDF.GetLobes(sourceSurface);
        const bool sourceHasNonDeltaLobes = (sourceLobes & (uint)LobeType::NonDelta) != 0;
        const bool sourceHasDeltaLobes = (sourceLobes & (uint)LobeType::Delta) != 0;
        
        if (sourceHasNonDeltaLobes)
        {
#if defined(SUBSURFACE_SCATTERING)
            if (sourceSurface.SubsurfaceData.HasSubsurface != 0) {
                direct += EvaluateSubsurfaceDiffuseNEE(sourceSurface, sourceInstance, sourcePayload, sourceRayCone, randomSeed, true);
                // Specular uses the standard path with diffuse suppressed
                Surface specSurface = sourceSurface;
                specSurface.DiffuseAlbedo = 0;
                StandardBSDF specBsdf = StandardBSDF::make(specSurface, sourceSurface.Normal, sourceBRDFContext.ViewDirection, true);
                direct += EvaluateDirectRadiance(sourceMaterial.Type, sourceMaterial.Feature, specSurface, sourceBRDFContext, sourceInstance, specBsdf, randomSeed, true);
            }
            else
#endif
                direct += EvaluateDirectRadiance(sourceMaterial.Type, sourceMaterial.Feature, sourceSurface, sourceBRDFContext, sourceInstance, sourceBSDF, randomSeed, true, evalPointLights);
        }
        
        // Delta lobe lighting: check if delta reflection/refraction directions see any analytical lights.
        // The sun's disk is tiny, so a mirror image of it can exceed what the output holds.
        if (sourceHasDeltaLobes)
        {
            direct += min(EvalDeltaLobeLighting(sourceSurface, sourceBRDFContext, sourceInstance, sourceBSDF, randomSeed, true), NRD_FP16_MAX);
        }
    }
#endif
    
    
    float3 direction;
#if defined(RAW_RADIANCE)
    MonteCarlo::BRDFWeight brdfWeight;
#endif

#if defined(NRD)
    float3 diffuseRadiance = directDiffuse;
    float3 specularRadiance = directSpecular;
#endif
    bool isSpecular = false;
    
#if defined(NRD)
     float diffHitDist = 0;     
     uint diffPathNum = 0;
     float specHitDist = NRD_FrontEnd_SpecHitDistAveraging_Begin();   
#elif defined(DLSS_RR)
    float specHitDist = 0.0f;
#endif

    RayDesc ray;
    Payload payload;

    Instance instance;
    LightingMaterialData material;

    Surface surface;
    BRDFContext brdfContext;

    StandardBSDF bsdf;
    
    RayCone rayCone;    
    
#if defined(SHARC)
    SharcState sharcState;
    SharcHitData sharcHitData;
#endif    
    
#if defined(DELTA_SPLIT)
    // Both sides are lit where they first land, then only one of them goes on to gather indirect light.
    // The refraction starts over from a handful of values: whatever it reads from the primary surface has to be kept
    // around while the reflection is traced, which every pixel pays for.
    DeltaLobe splitReflection = DeltaLobe::make();
    DeltaLobe splitTransmission = DeltaLobe::make();
    bool deltaSplit = false;

    if (sourceSurface.SpecTrans >= 1.0f && sourceSurface.CoatStrength <= 0.0f && sourceSurface.FuzzWeight <= 0.0f &&
        (sourceBSDF.GetLobes(sourceSurface) & (uint)LobeType::NonDelta) == 0)
    {
        DeltaLobe sourceDeltaLobes[cMaxDeltaLobes];
        int sourceDeltaLobeCount;
        float sourceNonDeltaPart;
        sourceBSDF.EvalDeltaLobes(sourceBRDFContext, sourceSurface, sourceDeltaLobes, sourceDeltaLobeCount, sourceNonDeltaPart);

        splitTransmission = sourceDeltaLobes[0];
        splitReflection = sourceDeltaLobes[1];
        deltaSplit = Color::RGBToLuminance(splitReflection.thp) >= kDeltaSplitMinThroughput &&
            Color::RGBToLuminance(splitTransmission.thp) >= kDeltaSplitMinThroughput;
    }

    const float splitReflectionLuminance = Color::RGBToLuminance(splitReflection.thp);
    const float splitReflectionP = deltaSplit ?
        clamp(splitReflectionLuminance / (splitReflectionLuminance + Color::RGBToLuminance(splitTransmission.thp)), 0.1f, 0.9f) : 0.0f;
    float3 splitAlbedo = 0.0f;

#   if defined(DLSS_RR)
    // Depth, normal and hit distance describe the water or glass, DLSS-RR finds the motion of the reflection with them.
    // The motion vectors are left for what is seen through it.
    if (deltaSplit)
        SpecularAlbedo[idx] = saturate(splitReflection.thp);
#   endif

    const uint pathsPerSample = deltaSplit ? 2 : 1;
#else
    const uint pathsPerSample = 1;
#endif

    [loop]
    for (uint i = 0; i < MAX_SAMPLES; i++)
    {
        const uint sampleIndex = Camera.FrameIndex * MAX_SAMPLES + i;
        randomSeed = InitRandomSeed(idx, size, sampleIndex);

#if defined(DELTA_SPLIT)
        const bool splitPicksReflection = deltaSplit && Random(randomSeed) < splitReflectionP;
        bool splitReflectionLanded = false;
#endif

#if defined(SHARC) && SHARC_UPDATE
        SharcInit(sharcState);
#endif
        
        surface = sourceSurface;
        brdfContext = sourceBRDFContext;
        bsdf = sourceBSDF;
        rayCone = sourceRayCone; 
        
        material = sourceMaterial;
        instance = sourceInstance;
        payload = sourcePayload;
        
        float3 faceNormalOriented = dot(brdfContext.ViewDirection, surface.FaceNormal) >= 0.0f ? surface.FaceNormal : -surface.FaceNormal;
#if LIGHTING_MODE != LIGHTING_MODE_DIFFUSE
        BSDFSample nextBsdfSample;
        bool nextBsdfValid;
        {
            float4 scatterSamples;
            float2 scatterExtraSamples;
            GenerateScatterBSDFSamples(idx, sampleIndex, 1, 0, scatterSamples, scatterExtraSamples);
            nextBsdfValid = bsdf.SampleBSDF(brdfContext, material.Feature, surface, nextBsdfSample, scatterSamples, scatterExtraSamples);
        }
#endif

#if defined(DELTA_SPLIT)
#   if USE_SIA_INTERPOLATION
        const float3 splitOrigin = OffsetRaySIA(surface.Position, faceNormalOriented, surface.SIAOffset, true);
#   else
        const float3 splitOrigin = OffsetRay(surface.Position, faceNormalOriented, surface.PositionError, true);
#   endif
        const float3 splitDirection = splitTransmission.dir;
        const uint3 splitPacked = f32tof16(splitTransmission.thp) | (f32tof16(surface.VolumeAbsorption) << 16);

        if (deltaSplit)
        {
            nextBsdfSample = MakeDeltaSample(splitReflection.dir, splitReflection.thp, LobeType::DeltaReflection);
            nextBsdfValid = true;
        }
#endif

        [loop]
        for (uint path = 0; path < pathsPerSample; path++)
        {
#if defined(DELTA_SPLIT)
        const bool splitIsTransmission = path != 0;
        bool splitLanded = false;

        // Refraction makes things look closer, by the ratio of the refractive indices
        float splitApparentDistance = primarySceneDistance;
        float splitRelativeIOR = 1.0f;
        bool splitBackgroundVisible = splitIsTransmission;

        if (splitIsTransmission)
        {
            surface = (Surface)0;
            surface.Primary = true;
            // Already offset, a face normal of zero keeps it as is
            surface.Position = splitOrigin;
            surface.VolumeAbsorption = float3(f16tof32(splitPacked.x >> 16), f16tof32(splitPacked.y >> 16), f16tof32(splitPacked.z >> 16));
            surface.IOR = sourceSurface.IOR;
            surface.IsThinSurface = sourceSurface.IsThinSurface;
            faceNormalOriented = 0.0f;
            rayCone = RayCone::make(Raytracing.PixelConeSpreadAngle * primarySceneDistance, Raytracing.PixelConeSpreadAngle);

            nextBsdfSample = MakeDeltaSample(splitDirection, f16tof32(splitPacked & 0xFFFF), LobeType::DeltaTransmission);
            nextBsdfValid = true;
        }

#endif

#if defined(NRD)
        float accumulatedHitDist = 0;
#endif

        float3 sampleRadiance = float3(0.0f, 0.0f, 0.0f);
        float3 throughput = float3(1.0f, 1.0f, 1.0f);
        bool arrivedViaDelta = false;
        float materialRoughnessPrev = 0.0f;
        bool isEnter = sourceIsEnter;
        bool isSpecularSample = false;
        uint diffuseBounceCount = 0;

#if defined(RESTIR_GI_CAPTURE)
        GISample giSample = GISample::make(surface);
        float3 giScatterThroughput = 0.0f;
        float giScatterPdf = 0.0f;
#endif

        // Water volume tracking for Beer-Lambert absorption
        bool insideWaterVolume = Camera.IsUnderwater != 0;
        float3 waterVolumeAbsorption = insideWaterVolume ? underwaterAbsorption : float3(0.0f, 0.0f, 0.0f);

#if defined(RAW_RADIANCE)
        float3 throughputDelta = float3(1.0f, 1.0f, 1.0f);
#endif

        // Entering and leaving water don't count as bounces, what's under water would get less indirect light than the shore
        uint maxBounces = MAX_BOUNCES;

        [loop]
        for (uint j = 0; j < maxBounces; j++)
        {
            BSDFSample bsdfSample;
            bool isPrimaryReplacement = false;

#if LIGHTING_MODE == LIGHTING_MODE_DIFFUSE
            float2 scatterSamples = GenerateScatterBSDFSamples2D(idx, sampleIndex, j + 1, diffuseBounceCount);
            direction = surface.Mul(SampleCosineHemisphere(scatterSamples));
            diffuseBounceCount++;

            throughput *= surface.AO;
            throughput *= surface.Albedo;
            
            const bool hasTransmission = false;
#else            
            bsdfSample = nextBsdfSample;
            bool isValid = nextBsdfValid;

            if (isValid)
                direction = bsdfSample.wo;
            else
                break;
            
            bool isDelta = bsdfSample.isLobe(LobeType::Delta);
            isSpecular = bsdfSample.isLobe(LobeType::Specular) || isDelta;
            if (bsdfSample.isLobe(LobeType::Diffuse))
                diffuseBounceCount++;
            
            if (j == 0)
                isSpecularSample = isSpecular;         
                  
            bool hasTransmission = bsdfSample.isLobe(LobeType::Transmission);
            isPrimaryReplacement = surface.Primary && isDelta;
            arrivedViaDelta = isDelta;

            throughput *= bsdfSample.isLobe(LobeType::Transmission) ? 1.f : surface.AO;

#   if defined(DELTA_SPLIT)
            if (splitIsTransmission && !splitLanded)
            {
                if (!hasTransmission)
                    splitBackgroundVisible = false;
                else if (!surface.IsThinSurface)
                    splitRelativeIOR *= isEnter ? 1.0f / surface.IOR : surface.IOR;
            }
#   endif

            // Track water volume entry/exit on transmission
            if (hasTransmission && any(surface.VolumeAbsorption > 0.0f))
            {
                // isEnter (front face) + transmission = entering volume
                insideWaterVolume = isEnter;
                waterVolumeAbsorption = insideWaterVolume ? surface.VolumeAbsorption : float3(0.0f, 0.0f, 0.0f);

                if (isEnter)
                    maxBounces++;
            }

#   if defined(RAW_RADIANCE)
            brdfWeight.diffuse = bsdfSample.isLobe(LobeType::DiffuseReflection) ? bsdfSample.weight : float3(0.f, 0.f, 0.f);
            brdfWeight.diffuse /= max(surface.DiffuseAlbedo, 1e-4f);
            brdfWeight.specular = (bsdfSample.isLobe(LobeType::SpecularReflection) || bsdfSample.isLobe(LobeType::DeltaReflection)) ? bsdfSample.weight : float3(0.f, 0.f, 0.f);
            brdfWeight.transmission = bsdfSample.isLobe(LobeType::Transmission) ? bsdfSample.weight : float3(0.f, 0.f, 0.f);

            float3 brdfWeightOriginal = brdfWeight.diffuse * surface.DiffuseAlbedo + brdfWeight.specular + brdfWeight.transmission;

#       if defined(SHARC) && SHARC_UPDATE
            throughput *= brdfWeightOriginal;
#       else
            if (j > 0) {
                throughput *= brdfWeightOriginal;
            } else {
                float3 brdfWeightRaw = bsdfSample.weight;

                throughputDelta = brdfWeightOriginal / brdfWeightRaw;

                throughput *= brdfWeightRaw;
            }
#       endif
#   else    // RAW_RADIANCE
            throughput *= bsdfSample.weight;
#   endif   // !RAW_RADIANCE

#   if defined(RESTIR_GI_CAPTURE)
            // Absorption comes after this, so it ends up in the sample's radiance
            if (giSurface && j == 0 && !isDelta)
            {
                giScatterThroughput = throughput;
                giScatterPdf = bsdfSample.pdf;
            }
#   endif
#endif  
            
#if defined(SHARC) && SHARC_UPDATE
            SharcSetThroughput(sharcState, throughput);
#else

#   if RUSSIAN_ROULETTE != 0          
#       if defined(RAW_RADIANCE)
        // Apply russian roulette based on the original throughput
        const float3 throughputColor = throughput * throughputDelta;
#       else
        const float3 throughputColor = throughput;
#       endif            
#   endif
            
#   if defined(RESTIR_GI_CAPTURE)
            // The boost of surviving a dark surface would be reused by brighter ones, as fireflies
#       if defined(DELTA_SPLIT)
            const bool allowRoulette = deltaSplit ? splitLanded : (!giSurface || j > 0);
#       else
            const bool allowRoulette = !giSurface || j > 0;
#       endif
#   elif defined(DELTA_SPLIT)
            const bool allowRoulette = !deltaSplit || splitLanded;
#   else
            const bool allowRoulette = true;
#   endif

#   if RUSSIAN_ROULETTE == 1
            const float rrVal = 1.0f - min(1.0f, Color::RGBToLuminance(throughputColor));              
            const float rrProb = allowRoulette && j > 0 ? min(rrVal, 0.95f) : 0.0f;

            if (Random(randomSeed) < rrProb)
                break;

            throughput /= (1.0f - rrProb); 
#   elif RUSSIAN_ROULETTE == 2
            const float rrVal = sqrt(Color::RGBToLuminance(throughputColor));            
            float rrProb = saturate(0.85 - rrVal);
            rrProb *= rrProb;

            rrProb = allowRoulette ? saturate(rrProb + max(0, ((float)((int)(j + MAX_BOUNCES) - (int)maxBounces) / (float)MAX_BOUNCES - 0.4f))) : 0.0f;

            if (Random(randomSeed) < rrProb)
                break;

            throughput /= (1.0f - rrProb);
#   endif
#endif
            
#if defined(SHARC)
            materialRoughnessPrev += bsdfSample.isLobe(LobeType::Diffuse) ? 1.0f : surface.Roughness;
#endif
            
#if USE_SIA_INTERPOLATION
            ray.Origin = OffsetRaySIA(surface.Position, faceNormalOriented, surface.SIAOffset, hasTransmission);
#else
            ray.Origin = OffsetRay(surface.Position, faceNormalOriented, surface.PositionError, hasTransmission);
#endif
            ray.Direction = direction;
            ray.TMin = 0.0f;  // Offset already handles precision, no additional offset needed
            ray.TMax = RAY_TMAX;


            if (!bsdfSample.isLobe(LobeType::Delta))
                rayCone = RayCone::make(rayCone.getWidth(), min(rayCone.getSpreadAngle() + ComputeRayConeSpreadAngleExpansionByScatterPDF(bsdfSample.pdf), 2.0 * K_PI));

            payload = TraceRayStandard(Scene, ray, randomSeed);
            
            rayCone = rayCone.propagateDistance(payload.hitDistance);

            // Apply Beer-Lambert volume absorption for water
            if (insideWaterVolume)
            {
                throughput *= exp(-waterVolumeAbsorption * payload.hitDistance);
            }
            
#if defined(NRD)
            if (j == 0)
                accumulatedHitDist = payload.Hit() ? payload.hitDistance : NRD_FP16_MAX;
#elif defined(DLSS_RR)
            // Distance from the primary surface, later bounces don't count
#   if defined(DELTA_SPLIT)
            if (j == 0 && isSpecularSample && !splitIsTransmission)
#   else
            if (j == 0 && isSpecularSample)
#   endif
                specHitDist = payload.Hit() ? payload.hitDistance : NRD_FP16_MAX;
#endif

#if defined(DELTA_SPLIT)
            if (splitIsTransmission && !splitLanded)
            {
                splitApparentDistance += payload.hitDistance * splitRelativeIOR;

                if (Color::RGBToLuminance(throughput) < kDeltaSplitMinRefraction)
                    break;
            }
#endif
            
            if (!payload.Hit())
            {
                float3 skyIrradiance = SampleSky(SkyHemisphere, direction) * Raytracing.Sky;

#if defined(DELTA_SPLIT)
                if (deltaSplit && !splitLanded && (j == 0 || splitIsTransmission))
                {
                    splitAlbedo += 0.5f * throughput;
#   if defined(DLSS_RR)
                    if (splitBackgroundVisible)
                    {
                        const float3 skyPosition = sourceDirection * kEnvironmentMapSceneDistance;
                        MotionVectors[idx] = computeMotionVectorCameraRelative(skyPosition, skyPosition + (Camera.Position - Camera.PositionPrev));
                    }
#   endif
                }
#endif

#if defined(RESTIR_GI_CAPTURE)
                if (j == 0 && giScatterPdf > 0.0f)
                    giSample.Start(surface.Position + direction * kGISkyDistance, -direction, giScatterThroughput, giScatterPdf);

                // ReSTIR GI owns everything past the second vertex
                if (giSample.started)
                {
                    giSample.Add(skyIrradiance, throughput);
                    break;
                }
#endif

#if defined(SHARC) && SHARC_UPDATE
                SharcUpdateMiss(sharcParameters, sharcState, skyIrradiance);
#else
                sampleRadiance += skyIrradiance * throughput;
#endif                
                break;
            }
            
            float3 localPosition = ray.Origin + direction * payload.hitDistance;

            surface = SurfaceMaker::make(localPosition, payload, direction, rayCone, instance, material, isPrimaryReplacement);

#if defined(EFFECT_PASSTHROUGH)         
            // Pass through Effect materials in bounce: accumulate emissive, continue ray unchanged
            bool effectMiss = false;
            [loop]
            for (uint effectBouncePass = 0; effectBouncePass < 16 && material.Type == Type::Effect; effectBouncePass++)
            {
#if defined(RESTIR_GI_CAPTURE)
                if (giSample.started)
                    giSample.Add(surface.Emissive, throughput);
                else
#endif
                sampleRadiance += surface.Emissive * throughput;
                float3 fn = dot(direction, surface.FaceNormal) <= 0.0f ? surface.FaceNormal : -surface.FaceNormal;
#if USE_SIA_INTERPOLATION
                ray.Origin = OffsetRaySIA(surface.Position, fn, surface.SIAOffset, true);
#else
                ray.Origin = OffsetRay(surface.Position, fn, surface.PositionError, true);
#endif
                ray.Direction = direction;
                ray.TMin = 0.0f;
                ray.TMax = RAY_TMAX;

                payload = TraceRayStandard(Scene, ray, randomSeed);
                rayCone = rayCone.propagateDistance(payload.hitDistance);

                if (insideWaterVolume)
                    throughput *= exp(-waterVolumeAbsorption * payload.hitDistance);

#if defined(DELTA_SPLIT)
                splitApparentDistance += payload.hitDistance * splitRelativeIOR;
#endif

                if (!payload.Hit())
                {
                    effectMiss = true;
                    break;
                }

                localPosition = ray.Origin + direction * payload.hitDistance;
                surface = SurfaceMaker::make(localPosition, payload, direction, rayCone, instance, material, isPrimaryReplacement);
            }

            if (effectMiss)
            {
                float3 skyIrradiance = SampleSky(SkyHemisphere, direction) * Raytracing.Sky;

#if defined(DELTA_SPLIT)
                if (deltaSplit && !splitLanded && (j == 0 || splitIsTransmission))
                {
                    splitAlbedo += 0.5f * throughput;
#   if defined(DLSS_RR)
                    if (splitBackgroundVisible)
                    {
                        const float3 skyPosition = sourceDirection * kEnvironmentMapSceneDistance;
                        MotionVectors[idx] = computeMotionVectorCameraRelative(skyPosition, skyPosition + (Camera.Position - Camera.PositionPrev));
                    }
#   endif
                }
#endif

#if defined(RESTIR_GI_CAPTURE)
                if (j == 0 && giScatterPdf > 0.0f)
                    giSample.Start(surface.Position + direction * kGISkyDistance, -direction, giScatterThroughput, giScatterPdf);

                if (giSample.started)
                {
                    giSample.Add(skyIrradiance, throughput);
                    break;
                }
#endif

#if defined(SHARC) && SHARC_UPDATE
                SharcUpdateMiss(sharcParameters, sharcState, skyIrradiance);
#else
                sampleRadiance += skyIrradiance * throughput;
#endif
                break;
            }
#endif
            
#if LIGHTING_MODE != LIGHTING_MODE_DIFFUSE
            // Light scattered under water leaves it without changing direction. Refracting it would lose the paths that
            // are reflected back or run out of bounces at the surface. The direction is the one above the water, so the
            // absorption has to follow the steeper path that light coming from there takes below it.
            if (material.Type == Type::Water && !arrivedViaDelta && dot(direction, surface.FaceNormal) > 0.0f)
            {
                const float cosAbove = max(dot(direction, surface.FaceNormal), kMinCosTheta);
                float cosBelow;
                const float waterFresnel = evalFresnelDielectric(1.0f / surface.IOR, cosAbove, cosBelow);
                const float excessDistance = payload.hitDistance * (1.0f - cosAbove / cosBelow);
                const float3 waterTransmittance = (1.0f - waterFresnel) * exp(min(waterVolumeAbsorption * excessDistance, 80.0f));

                nextBsdfSample = MakeDeltaSample(direction, waterTransmittance, LobeType::DeltaTransmission);
                nextBsdfValid = true;
                isEnter = false;
                faceNormalOriented = -surface.FaceNormal;
                maxBounces++;
                continue;
            }
#endif

            // ReSTIR GI: capture secondary surface geometry before SHaRC may terminate the path
#if defined(RESTIR_GI_CAPTURE)
            // The lighting of hair and transmissive surfaces depends too much on the view direction to be reused.
            // Hair still does it for itself: most rays leaving it hit more hair, there would be little left to resample.
            const bool giReusableHit = surface.SpecTrans <= 0.0f &&
                (material.Feature != Feature::kHairTint || sourceMaterial.Feature == Feature::kHairTint);

            if (j == 0 && giScatterPdf > 0.0f && giReusableHit)
            {
                const float3 captureNormal = dot(surface.FaceNormal, -direction) >= 0.0f ? surface.Normal : -surface.Normal;
                giSample.Start(surface.Position, captureNormal, giScatterThroughput, giScatterPdf);
            }
#endif

#if defined(SHARC)
            sharcHitData.positionWorld = surface.Position;
            sharcHitData.normalWorld = surface.GeomNormal;

#   if SHARC_ENABLE_SH_ENCODING
            sharcHitData.radianceDirectionWorld = -direction;
            sharcHitData.radianceDirectionWeight = saturate(1.0f - materialRoughnessPrev);
#   endif // SHARC_ENABLE_SH_ENCODING

#   if SHARC_SEPARATE_EMISSIVE
            sharcHitData.emissive = surface.Emissive;
#   endif // SHARC_SEPARATE_EMISSIVE

#   if !SHARC_UPDATE
            uint gridLevel = HashGridGetLevel(surface.Position, sharcParameters.hashGridParameters);
            float voxelSize = HashGridGetVoxelSize(gridLevel, sharcParameters.hashGridParameters);
            bool isValidHit = payload.hitDistance > voxelSize * sqrt(3.0f);
            
            if (isValidHit) {
                materialRoughnessPrev = min(materialRoughnessPrev, 0.99f);
                float a2 = materialRoughnessPrev * materialRoughnessPrev * materialRoughnessPrev * materialRoughnessPrev;
                float footprint = payload.hitDistance * sqrt(0.5f * a2 / max(1.0f - a2, DIV_EPSILON));
                isValidHit &= footprint > voxelSize;
                isValidHit &= material.Feature != Feature::kHairTint;
            }

            float3 sharcRadiance;
            if (!arrivedViaDelta && isValidHit && SharcGetCachedRadiance(sharcParameters, sharcHitData, sharcRadiance, false))
            {
#if defined(RESTIR_GI_CAPTURE)
                if (giSample.started)
                {
                    giSample.Add(sharcRadiance, throughput);
                    break;
                }
#endif

                sampleRadiance += sharcRadiance * throughput;
                break;
            }
#   endif // !SHARC_UPDATE
#endif // SHARC  
            
            brdfContext = BRDFContext::make(surface, -direction);
            isEnter = dot(surface.FaceNormal, brdfContext.ViewDirection) >= 0.0f;
            if (!isEnter) {
                surface.FlipNormal();
                brdfContext.NdotV = saturate(dot(surface.Normal, brdfContext.ViewDirection));
            }

            AdjustShadingNormal(surface, brdfContext, true, false);  // Adjusts the normal of the supplied shading frame to reduce black pixels due to back-facing view direction.
            bsdf = StandardBSDF::make(surface, surface.Normal, brdfContext.ViewDirection, isEnter);

            faceNormalOriented = dot(brdfContext.ViewDirection, surface.FaceNormal) >= 0.0f ? surface.FaceNormal : -surface.FaceNormal;
#if LIGHTING_MODE != LIGHTING_MODE_DIFFUSE
            if (j + 1 < maxBounces)
            {
                float4 scatterSamples;
                float2 scatterExtraSamples;
                GenerateScatterBSDFSamples(idx, sampleIndex, j + 2, diffuseBounceCount, scatterSamples, scatterExtraSamples);
                nextBsdfValid = bsdf.SampleBSDF(brdfContext, material.Feature, surface, nextBsdfSample, scatterSamples, scatterExtraSamples);
            }
            else
            {
                nextBsdfValid = false;
                nextBsdfSample = (BSDFSample)0;
            }
#endif

            // Direct lighting with delta lobe support
            float3 directRadiance = 0.0f;
            const uint bounceLobes = bsdf.GetLobes(surface);
            const bool bounceHasNonDeltaLobes = (bounceLobes & (uint)LobeType::NonDelta) != 0;
            const bool bounceHasDeltaLobes = (bounceLobes & (uint)LobeType::Delta) != 0;

            DeltaLobe bounceDeltaLobes[cMaxDeltaLobes];
            [unroll]
            for (uint lobe = 0; lobe < cMaxDeltaLobes; lobe++)
                bounceDeltaLobes[lobe] = DeltaLobe::make();

            if (bounceHasDeltaLobes)
            {
                int deltaLobeCount;
                float nonDeltaPart;
                bsdf.EvalDeltaLobes(brdfContext, surface, bounceDeltaLobes, deltaLobeCount, nonDeltaPart);
            }
            
            if (bounceHasNonDeltaLobes)
            {
                directRadiance += EvaluateDirectRadiance(material.Type, material.Feature, surface, brdfContext, instance, bsdf, randomSeed, surface.Primary);
            }
            
            // Delta lobe lighting: check if delta reflection/refraction directions see any analytical lights
            if (bounceHasDeltaLobes)
            {
                directRadiance += EvalDeltaLobeLighting(surface, instance, bounceDeltaLobes, randomSeed, surface.Primary);
            }
            
#if defined(RESTIR_GI_CAPTURE)
            if (giSample.started)
            {
                giSample.Add(directRadiance + surface.Emissive, throughput);
                continue;
            }
#endif

#if defined(SHARC) && SHARC_UPDATE
            sampleRadiance += directRadiance * throughput;
            if (!SharcUpdateHit(sharcParameters, sharcState, sharcHitData, directRadiance, Random(randomSeed)))
                return;

            throughput = float3(1.0f, 1.0f, 1.0f);
#else
            sampleRadiance += directRadiance * throughput;
            sampleRadiance += surface.Emissive * throughput;
#endif

#if defined(DELTA_SPLIT)
            if (deltaSplit && !splitLanded)
            {
                const bool splitLands = bounceHasNonDeltaLobes || j >= kDeltaSplitMaxInterfaces;

                // Neutral when it's more water or glass
                if (splitIsTransmission ? splitLands : j == 0)
                    splitAlbedo += (bounceHasNonDeltaLobes ? surface.DiffuseAlbedo : 0.5f) * throughput;

                if (splitIsTransmission)
                {
#   if defined(DLSS_RR)
                    // As if it was on the primary ray
                    if (splitBackgroundVisible)
                    {
                        const float3 backgroundPosition = sourceDirection * splitApparentDistance;
                        MotionVectors[idx] = computeMotionVectorCameraRelative(backgroundPosition,
                            backgroundPosition + (surface.PrevCameraRelativePosition - surface.CameraRelativePosition));
                    }
#   endif

                    // Keep going through further glass: picking its faint reflection now and then would only add noise
                    // to the guides
                    const DeltaLobe nextTransmission = bounceDeltaLobes[0];
                    if (!bounceHasNonDeltaLobes && nextBsdfValid && nextTransmission.probability >= 0.5f)
                        nextBsdfSample = MakeDeltaSample(nextTransmission.dir, nextTransmission.thp / nextTransmission.probability, LobeType::DeltaTransmission);
                }

                if (splitLands)
                {
                    splitLanded = true;

                    // A reflection that only finds sky leaves the refraction as the one to follow
                    if (splitIsTransmission)
                    {
                        if (splitReflectionLanded)
                        {
                            if (splitPicksReflection)
                                break;
                            throughput /= 1.0f - splitReflectionP;
                        }
                    }
                    else
                    {
                        splitReflectionLanded = true;
                        if (!splitPicksReflection)
                            break;
                        throughput /= splitReflectionP;
                    }
                }
            }
#endif
        }

#if defined(RESTIR_GI_CAPTURE)
        if (giSurface)
        {
            SecondaryGBufPositionNormal[idx] = float4(giSample.position, asfloat(PSD_PackOct(giSample.normal)));
            SecondaryGBufRadiance[idx] = float4(select(isfinite(giSample.radiance), giSample.radiance, 0.0f), giSample.pdf);
        }
#endif

#if defined(NRD)
#   if defined(NRD_REBLUR)
        float normHitDist = REBLUR_FrontEnd_GetNormHitDist(accumulatedHitDist, depthVS, Raytracing.HitDistSettings.xyz, isSpecularSample ? (sourceSurface.CoatStrength > 0 ? sourceSurface.CoatRoughness : sourceSurface.Roughness) : 1.0);
#   else
        float normHitDist = NRD_FrontEnd_TrimHitDistance(accumulatedHitDist, 0.05f);
#   endif
        
#   if defined(DELTA_SPLIT)
        if (splitIsTransmission) {
            // The specular hit distance is the reflection's
        } else
#   endif
        if (isSpecularSample) {
            NRD_FrontEnd_SpecHitDistAveraging_Add(specHitDist, normHitDist);        
        } else {
            diffHitDist += normHitDist;
            diffPathNum++;
        }
#endif        
        
#if defined(NRD)
        if (isSpecularSample)
            specularRadiance += sampleRadiance;
        else
            diffuseRadiance += sampleRadiance;
#else
        direct += sampleRadiance / MAX_SAMPLES;
#endif
        }

#if defined(SHARC) && SHARC_UPDATE
        return;
#endif
    }

#if defined(NRD)
    NRD_FrontEnd_SpecHitDistAveraging_End(specHitDist);
    diffHitDist *= diffPathNum > 0 ? 1.0f / float(diffPathNum) : 0.0f;
    diffuseRadiance /= MAX_SAMPLES;
    specularRadiance /= MAX_SAMPLES;
    // A lobe that was not sampled must stay at exactly 0, NRD reconstructs its hit distance from the neighbours
#endif        

#if !(defined(SHARC) && SHARC_UPDATE)
    // Apply primary ray water absorption when camera is underwater
    if (Camera.IsUnderwater != 0 && any(underwaterAbsorption > 0.0f))
    {
        float3 primaryWaterAttenuation = exp(-underwaterAbsorption * sourcePayload.hitDistance);
        primaryEmissive *= primaryWaterAttenuation;
        direct *= primaryWaterAttenuation;
#   if defined(NRD)
        diffuseRadiance *= primaryWaterAttenuation;
        specularRadiance *= primaryWaterAttenuation;
#   endif
    }
    
#if defined(NRD)
    float3 diffFactor, specFactor;
    NRD_MaterialFactors(sourceSurface.Normal, sourceBRDFContext.ViewDirection, sourceSurface.DiffuseAlbedo, sourceSurface.F0, sourceSurface.Roughness, diffFactor, specFactor);    

    diffuseRadiance /= diffFactor;
    specularRadiance /= specFactor;    
    
    Output[idx] = float4(primaryEmissive, 1.0f);
#   if defined(NRD_REBLUR)
    DiffuseRadiance[idx] = REBLUR_FrontEnd_PackRadianceAndNormHitDist(diffuseRadiance, diffHitDist, true);
    SpecularRadiance[idx] = REBLUR_FrontEnd_PackRadianceAndNormHitDist(specularRadiance, specHitDist, true);  
#   else
    DiffuseRadiance[idx] = RELAX_FrontEnd_PackRadianceAndHitDist(diffuseRadiance, diffHitDist, true);
    SpecularRadiance[idx] = RELAX_FrontEnd_PackRadianceAndHitDist(specularRadiance, specHitDist, true);  
#   endif  
    
    DiffuseFactor[idx] = diffFactor;
    SpecularFactor[idx] = specFactor;    
#else    
    Output[idx] = float4(LLTrueLinearToGamma(direct), 1.0f);

#   if defined(DLSS_RR)
    SpecularHitDistance[idx] = specHitDist;

#       if defined(DELTA_SPLIT)
    if (deltaSplit)
        DiffuseAlbedo[idx] = saturate(splitAlbedo / MAX_SAMPLES);
#       endif
#   endif    
#endif
        
#endif    
}
