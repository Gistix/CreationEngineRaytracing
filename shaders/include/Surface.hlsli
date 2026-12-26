#ifndef SURFACE_HLSL
#define SURFACE_HLSL

#include "include/Common.hlsli"
#include "include/PBR.hlsli"
#include "raytracing/include/AdvancedSettings.hlsli"

struct Subsurface
{
    float3 TransmissionColor;
    float Scale;
    float3 ScatteringColor;
    float Anisotropy;
    uint HasSubsurface;
};

struct Surface
{
    bool Primary;
    
    float3 Position;
    float3 CameraRelativePosition;
    float3 PrevCameraRelativePosition;
    float3 GeomNormal;
    float3 GeomTangent;
    float3 Normal;
    float3 Tangent;
    float3 Bitangent;
    float3 FaceNormal;
    float3 Albedo;
#if defined(RASTER)
    float Alpha;
#endif
    float3 DiffuseAlbedo;
    float Roughness;
    float Metallic;
    float3 Emissive;
    float AO;
    float3 F0;
    float IOR;
    float3 TransmissionColor;
    float3 VolumeAbsorption;
#if defined(SUBSURFACE_SCATTERING)
    Subsurface SubsurfaceData;
#endif
    float DiffTrans;
    float SpecTrans;
    bool IsThinSurface;

    float3 CoatColor;
    float CoatStrength;
    float CoatRoughness;
    float3 CoatF0;
    float3 CoatNormal;
    float3 CoatTangent;
    float3 CoatBitangent;

    float3 FuzzColor;
    float FuzzWeight;

#if defined(GLINT)
    float GlintScreenSpaceScale;
    float GlintLogMicrofacetDensity;
    float GlintMicrofacetRoughness;
    float GlintDensityRandomization;
    float2 GlintTexCoord;
#endif

    float MipLevel;
#if defined(RASTER)
    // Screen space derivatives of the material's texture coordinates
    float2 TexCoordDdx;
    float2 TexCoordDdy;
#endif
    float PositionError;
#if USE_SIA_INTERPOLATION
    float SIAOffset; // NVIDIA SIA safe spawn offset distance
#endif

    float3 Mul(float3 tangentSample)
    {
        return Tangent * tangentSample.x +
               Bitangent * tangentSample.y +
               Normal * tangentSample.z;
    }

    float3 ToLocal(float3 v)
    {
        return float3(
            dot(v, Tangent),
            dot(v, Bitangent),
            dot(v, Normal)
        );
    }

    float3 FromLocal(float3 v)
    {
        return Mul(v);
    }

    float3 CoatToLocal(float3 v)
    {
        return float3(
            dot(v, CoatTangent),
            dot(v, CoatBitangent),
            dot(v, CoatNormal)
        );
    }

    float3 CoatFromLocal(float3 v)
    {
        return CoatTangent * v.x +
               CoatBitangent * v.y +
               CoatNormal * v.z;
    }

    void FlipNormal()
    {
        Normal = -Normal;
        GeomNormal = -GeomNormal;
        FaceNormal = -FaceNormal;
    }
    
};

struct BRDFContext {
    float3 ViewDirection;
    float NdotV;

    void __init(Surface surface, float3 viewDirection)
    {
        ViewDirection = viewDirection;
        NdotV = saturate(dot(surface.Normal, viewDirection));
    }   
    
    static BRDFContext make(Surface surface, float3 viewDirection) 
    { 
        BRDFContext ret;         
        ret.__init(surface, viewDirection); 
        return ret; 
    }   
};

float4 SampleMaterial(Texture2D<float4> materialTexture, SamplerState materialSampler, float2 texCoord, Surface surface)
{
#if defined(RASTER)
    return materialTexture.SampleGrad(materialSampler, texCoord, surface.TexCoordDdx, surface.TexCoordDdy);
#else
    return materialTexture.SampleLevel(materialSampler, texCoord, surface.MipLevel);
#endif
}

#endif // SURFACE_HLSL
