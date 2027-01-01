#ifndef LIGHTING_MATERIAL_FUNC_HLSL
#define LIGHTING_MATERIAL_FUNC_HLSL

#include "include/Common.hlsli"
#include "include/ColorConversions.hlsli"
#include "include/Surface.hlsli"
#include "include/Utils/VanillaToPBR.hlsli"
#include "interop/Properties.hlsli"
#include "interop/Material/MaterialBaseData.hlsli"
#include "interop/Material/Fallout4/LightingMaterialData.hlsli"
#include "interop/Material/Fallout4/EnvmapMaterialData.hlsli"
#include "interop/Material/Fallout4/EyeMaterialData.hlsli"
#include "interop/Material/Fallout4/GlowmapMaterialData.hlsli"
#include "interop/Material/Fallout4/FacegenTintMaterialData.hlsli"
#include "interop/Material/Fallout4/PBRMaterialData.hlsli"

#include "include/Material/Fallout4/Common.hlsli"

void LightingMaterial(inout Surface surface, in float2 texCoord0, in float4 vertexColor, in float3 normalWS, in float3 tangentWS, in float3 bitangentWS, in Mesh mesh, Properties props, float4 boneRotation, float3 viewDir, float dist)
{
    LightingMaterialData material = Materials[0].Load<LightingMaterialData>(mesh.GetMaterialOffset());

    Texture2D diffuseTexture = Textures[NonUniformResourceIndex(material.DiffuseTexture)];
    float4 diffuse = diffuseTexture.SampleLevel(DefaultSampler, texCoord0, surface.MipLevel);

    Texture2D normalTexture = Textures[NonUniformResourceIndex(material.NormalTexture)];
    float3 normalMap = normalTexture.SampleLevel(DefaultSampler, texCoord0, surface.MipLevel).xyz;

    Texture2D specMaskTexture = Textures[NonUniformResourceIndex(material.SmoothnessSpecMaskTexture)];
    float4 specMask = specMaskTexture.SampleLevel(DefaultSampler, texCoord0, surface.MipLevel);

    const bool isTruePBR = material.Type == Type::TruePBR;

    const float3 linearVertexColor = isTruePBR ?
        TransferFunctions::SRGBToLinear(saturate(vertexColor.xyz)) :
        pow(saturate(vertexColor.xyz), 2.2f);

    surface.Albedo = diffuse.xyz * linearVertexColor;

    // Grayscale to palette (gradient remap, hair among others): the albedo's green channel is the palette
    // column and LookupScale picks the row, as in the vanilla GRADIENT_REMAP permutation.
    [branch]
    if (props.ShaderFlags & ShaderFlags::kGrayscaleToPaletteColor)
    {
        const float gradientU = pow(saturate(diffuse.y), 1.0f / 2.2f);
        float gradientV = material.LookupScale;
        if (props.ShaderFlags & ShaderFlags::kVertexColors)
            gradientV -= 1.0f - saturate(vertexColor.x);

        Texture2D lookupTexture = Textures[NonUniformResourceIndex(material.LookupTexture)];
        surface.Albedo = lookupTexture.SampleLevel(ClampSampler, float2(gradientU, gradientV), 0).xyz;
    }

    // Skin tint: soft light in gamma space, weighted by the tint alpha, as in the vanilla SKIN_TINT permutation.
    [branch]
    if (material.Feature == Feature::kSkinTint)
    {
        const FacegenTintMaterialDataExtra tint = Materials[0].Load<FacegenTintMaterialDataExtra>(mesh.GetMaterialOffset() + kLightingSize);

        const float3 base = pow(saturate(surface.Albedo), 1.0f / 2.2f);
        const float3 tintColor = saturate(float3(tint.TintColor));
        const float3 low = 2.0f * base * tintColor + base * base * (1.0f - 2.0f * tintColor);
        const float3 high = sqrt(base) * (2.0f * tintColor - 1.0f) + 2.0f * base * (1.0f - tintColor);
        const float3 tinted = pow(select(tintColor < 0.5f, low, high), 2.2f);

        surface.Albedo = lerp(surface.Albedo, tinted, saturate(float(tint.TintWeight)));
    }
    
    if (props.ShaderFlags & ShaderFlags::kModelSpaceNormals)
    {
        // Swizzle matches vanilla shaders        
        normalMap = normalize(normalMap.xzy * 2.0f - 1.0f);
        
        if (mesh.Type == MeshType::Skinned || mesh.Type == MeshType::Dynamic)
        {
            surface.Normal = RotateByQuaternion(normalMap, boneRotation);
        }
        else
        {
            surface.Normal = normalMap;
        }
        
        CreateOrthonormalBasis(surface.Normal, surface.Tangent, surface.Bitangent);
        
        // Use shading values since the geometry ones aren't available
        surface.GeomNormal = surface.Normal;
        surface.GeomTangent = surface.Tangent;
    }
    else
    {
        NormalMap(
            normalMap.xy,
            normalWS, tangentWS, bitangentWS,
            surface.Normal, surface.Tangent, surface.Bitangent
        );
    }
    
    PBRMaterialDataExtra pbr = (PBRMaterialDataExtra)0;

    [branch]
    if (isTruePBR)
    {
        pbr = Materials[0].Load<PBRMaterialDataExtra>(mesh.GetMaterialOffset() + kLightingSize);

        // The host binds the RMAOS map in place of the spec mask
        surface.Roughness = saturate(specMask.x * pbr.RoughnessScale);
        surface.Metallic = saturate(specMask.y);
        surface.AO = specMask.z;
        surface.F0 = pbr.SpecularLevel * specMask.w;
    }
    else
    {
        // Matches 1:1 with PBR
        surface.Roughness = 1.0f - saturate(material.Smoothness * specMask.y);

        // SpecMask B channel is unused by the game, so we can safely use it to store our metallic map
        surface.Metallic = specMask.z;
    }

    // Skin and eyes, as in the Skyrim material
    [branch]
    if ((material.Feature == Feature::kFaceGen || material.Feature == Feature::kSkinTint) && !(props.AlphaFlags & AlphaFlags::Additive))
    {
        surface.F0 = 0.02776f;
        surface.Metallic = 0.0f;
#if defined(SUBSURFACE_SCATTERING)
        surface.SubsurfaceData.HasSubsurface = 1;
        surface.SubsurfaceData.Anisotropy = -0.5f;

        // Typical skin values
        surface.SubsurfaceData.ScatteringColor = LinearSRGBToWorking(float3(4.820f, 1.690f, 1.090f));
        surface.SubsurfaceData.TransmissionColor = surface.Albedo;
        surface.SubsurfaceData.Scale = 1.0f;
#endif

        [branch]
        if (SKINSETTINGS.skinParams.w > 0.0f)
        {
            surface.Albedo *= SKINSETTINGS.skinParams2.w;
            surface.Roughness = SKINSETTINGS.skinParams.x;
            surface.F0 = SKINSETTINGS.skinParams2.zzz;

            // Skin coat layer (second specular lobe)
            surface.CoatStrength = SKINSETTINGS.skinParams2.x;
            surface.CoatRoughness = SKINSETTINGS.skinParams.y;
            surface.CoatF0 = float3(0.04f, 0.04f, 0.04f);
            surface.CoatNormal = surface.Normal;
        }
    }
    else if (material.Feature == Feature::kEye)
    {
        surface.Roughness = 0.2f;
        surface.F0 = 0.02776f;
        surface.Metallic = 0.0f;
#if defined(SUBSURFACE_SCATTERING)
        surface.SubsurfaceData.HasSubsurface = 1;
        surface.SubsurfaceData.Anisotropy = -0.5f;

        // Typical eye values
        surface.SubsurfaceData.ScatteringColor = float3(0.482f, 0.169f, 0.109f);
        surface.SubsurfaceData.TransmissionColor = surface.Albedo;
        surface.SubsurfaceData.Scale = 10.0f;
#endif

        surface.CoatStrength = 1.0f;
        surface.CoatRoughness = 0.0f;
        surface.CoatF0 = 0.026f;
    }

#if HAIR_MODE
    [branch]
    if (material.Feature == Feature::kHairTint)
    {
        [branch]
        if (HAIRSETTINGS.Enabled)
        {
            surface.Roughness = 1.0f - saturate(HAIRSETTINGS.HairGlossiness * 0.01f);
            surface.Albedo = saturate(surface.Albedo * HAIRSETTINGS.BaseColorMult);
        }

        // Unblended glowmap hair keeps a tangent-space strand direction in the glow slot (vanilla HAIR && !BLEND)
        [branch]
        if ((props.ShaderFlags & ShaderFlags::kGlowMap) && !(props.AlphaFlags & AlphaFlags::Blend))
        {
            const GlowmapMaterialDataExtra flowData = Materials[0].Load<GlowmapMaterialDataExtra>(mesh.GetMaterialOffset() + kLightingSize);
            const float3 flow = Textures[NonUniformResourceIndex(flowData.GlowTexture)].SampleLevel(DefaultSampler, texCoord0, surface.MipLevel).xyz * 2.0f - 1.0f;

            float3 strand = flow.x * tangentWS + flow.y * bitangentWS + flow.z * normalWS;
            strand -= surface.Normal * dot(strand, surface.Normal);

            [branch]
            if (dot(strand, strand) > 1e-6f)
            {
                surface.Bitangent = normalize(strand);

                const float handedness = (dot(cross(surface.Normal, surface.Tangent), surface.Bitangent) < 0.0f) ? -1.0f : 1.0f;
                surface.Tangent = normalize(cross(surface.Bitangent, surface.Normal)) * handedness;
            }
        }
    }
#endif
    
    [branch]
    if (isTruePBR)
    {
        // The scale applies to the linear color, unlike vanilla; emission needs a texture (black without one)
        const float3 emissive = Textures[NonUniformResourceIndex(pbr.EmissiveTexture)].SampleLevel(DefaultSampler, texCoord0, surface.MipLevel).rgb;
        surface.Emissive = emissive * TransferFunctions::SRGBToLinear(max(props.EmissiveColor.rgb, 0.0f)) * props.EmissiveColor.a * (surface.Primary ? 1.0f : LIGHTINGSETTINGS.Emissive);

        // A palette takes the vertex color as its row offset
        if (!(props.ShaderFlags & ShaderFlags::kGrayscaleToPaletteColor))
            surface.Emissive *= linearVertexColor;
    }
    else if (props.ShaderFlags & ShaderFlags::kOwnEmit)
    {
        // The game linearizes the scaled emit color (BSLightingShader::SetupGeometry)
        surface.Emissive = pow(max(props.EmissiveColor.rgb * props.EmissiveColor.a, 0.0f), 2.2f) * (surface.Primary ? 1.0f : LIGHTINGSETTINGS.Emissive);
        
        [branch]
        if (material.Feature == Feature::kGlowMap)
        {
            GlowmapMaterialDataExtra glowData = Materials[0].Load<GlowmapMaterialDataExtra>(mesh.GetMaterialOffset() + kLightingSize);
            Texture2D glowTexture = Textures[NonUniformResourceIndex(glowData.GlowTexture)];
            surface.Emissive *= glowTexture.SampleLevel(DefaultSampler, texCoord0, surface.MipLevel).rgb;
        }
    }

    // Terminal and Pip-Boy screens: the game samples the menu render target through a refraction offset (the
    // screen glass), in view space, and adds it to the albedo and emissive scaled by the renderer intensities
    [branch]
    if ((props.ShaderFlags & ShaderFlags::kMenuScreen) && (LIGHTINGSETTINGS.MenuScreenDiffuse > 0.0f || LIGHTINGSETTINGS.MenuScreenEmit > 0.0f))
    {
        const float3 viewRight = float3(Camera.ViewInverse[0][0], Camera.ViewInverse[1][0], Camera.ViewInverse[2][0]);
        const float3 viewUp = float3(Camera.ViewInverse[0][1], Camera.ViewInverse[1][1], Camera.ViewInverse[2][1]);

        const float3 refraction = (2.0f * surface.Normal - viewDir / max(dot(viewDir, surface.Normal), 1e-3f)) * LIGHTINGSETTINGS.MenuScreenGlassDepth;
        const float2 menuUV = texCoord0 + float2(dot(refraction, viewRight), -dot(refraction, viewUp)) * LIGHTINGSETTINGS.MenuScreenRefraction;

        Texture2D menuTexture = Textures[LIGHTINGSETTINGS.MenuScreenTexture];
        const float3 menu = pow(max(menuTexture.SampleLevel(DefaultSampler, menuUV, 0).rgb, 0.0f), 2.2f);

        surface.Albedo += menu * LIGHTINGSETTINGS.MenuScreenDiffuse;
        surface.Emissive += menu * LIGHTINGSETTINGS.MenuScreenEmit * (surface.Primary ? 1.0f : LIGHTINGSETTINGS.Emissive);
    }
    
    float alpha = diffuse.a * material.MaterialAlpha;
    
    [branch]
    if (props.AlphaFlags != AlphaFlags::None)
    {
        alpha *= props.Alpha;
        
        [branch]
        if (props.AlphaFlags & AlphaFlags::Transmission)
        {
            surface.TransmissionColor = lerp(float3(1.0f, 1.0f, 1.0f), surface.Albedo, alpha);
            surface.Albedo *= alpha;
            surface.Metallic *= alpha;
            surface.Emissive *= alpha;
            surface.SpecTrans = 1.0f;
            surface.IsThinSurface = true;
        }

        [branch]
        if (props.AlphaFlags & AlphaFlags::Additive)
        {
            surface.Emissive *= alpha;
            surface.Albedo = 0.0f;
            surface.Metallic = 0.0f;
            surface.Roughness = 0.0f;
            surface.TransmissionColor = 1.0f;
            surface.SpecTrans = 1.0f;
            surface.F0 = 0.04f;
        }
    }
}

#endif // LIGHTING_MATERIAL_FUNC_HLSL

