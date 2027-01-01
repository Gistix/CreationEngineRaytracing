#ifndef TRANSPARENCY_HLSLI
#define TRANSPARENCY_HLSLI

#include "include/Common.hlsli"
#include "include/Common/BRDF.hlsli"
#include "include/PBR.hlsli"
#include "raytracing/include/Common.hlsli"

#include "raytracing/include/Payload.hlsli"
#include "raytracing/include/Geometry.hlsli"

#include "include/Surface.hlsli"
#include "include/SurfaceMaker.hlsli"

#include "interop/Properties.hlsli"
#include "interop/Material/MaterialBaseData.hlsli"
#if defined(SKYRIM)
#   include "interop/Material/Skyrim/LightingMaterialData.hlsli"
#   include "interop/Material/Skyrim/WaterMaterialData.hlsli"
#   include "interop/Material/Skyrim/GlowmapMaterialData.hlsli"
#   include "interop/Material/Skyrim/PBRMaterialData.hlsli"
#   include "interop/Material/Skyrim/DistantTreeMaterialData.hlsli"
#elif defined(FALLOUT4)
#   include "interop/Material/Fallout4/LightingMaterialData.hlsli"
#   include "interop/Material/Fallout4/EffectMaterialData.hlsli"
#   include "interop/Material/Fallout4/WaterMaterialData.hlsli"
#   include "interop/Material/Fallout4/GlowmapMaterialData.hlsli"
#endif

// Skyrim clamps grass textures, Fallout 4 draws grass with the lighting shader's wrapping sampler
bool UsesDefaultSampler(uint16_t materialType)
{
#if defined(FALLOUT4)
    return true;
#else
    return materialType != Type::Grass;
#endif
}

// Whether the material scales its base color alpha and tints transmission as a lighting material does
bool IsLightingMaterial(uint16_t materialType)
{
#if defined(FALLOUT4)
    return materialType == Type::Lighting || materialType == Type::TruePBR;
#else
    return materialType == Type::Lighting;
#endif
}

// Whether the vertex color alpha scales the surface alpha. Skyrim gates it on the vertex alpha flag; Fallout 4
// applies the vertex color whenever the shape has one (the vanilla VC permutation), which hairline and beard
// shapes use to fade out.
bool UsesVertexColorAlpha(Properties props, Mesh mesh, uint16_t materialType)
{
#if defined(FALLOUT4)
    // Grass stores its wind weight there
    const bool vertexAlpha = (props.ShaderFlags & ShaderFlags::kVertexColors) != 0 && materialType != Type::Grass;
#else
    const bool vertexAlpha = (props.ShaderFlags & ShaderFlags::kVertexAlpha) != 0;
#endif
    return vertexAlpha && !(props.ShaderFlags & ShaderFlags::kTreeAnim) && mesh.VertexDesc.HasFlag(VertexFlags::Colors);
}

// Raster clips LOD land and objects against the LODClipVolume ellipsoid (e.g. Diamond City), those
// clusters are forced non-opaque so their hits inside the volume can be rejected here
bool IsInsideLODClipVolume(Properties props, float3 positionWS)
{
#if defined(FALLOUT4)
    [branch]
    if (Raytracing.LODClipVolumeActive != 0 && (props.ShaderFlags & (ShaderFlags::kLODLandscape | ShaderFlags::kLODObjects)) != 0)
        return length((positionWS - Raytracing.LODClipVolumeCenter) / Raytracing.LODClipVolumeRadii) < 1.0f;
#endif
    return false;
}

bool ConsiderTransparentMaterial(uint instanceIndex, uint geometryIndex, uint primitiveIndex, float2 barycentrics, float3 hitPosition, inout uint randomSeed)
{
    Instance instance;
    uint meshSlot;
    Mesh mesh = GetMesh(instanceIndex, geometryIndex, instance, meshSlot);
    if (mesh.Type == MeshType::MergedInstance)
        geometryIndex = ResolveMergedInstance(mesh, primitiveIndex);

    Properties props = GetMeshProperties(meshSlot);
    if (IsInsideLODClipVolume(props, hitPosition))
        return false;

    MaterialBaseData baseMaterial = Materials[0].Load<MaterialBaseData>(mesh.GetMaterialOffset());
    
    if (baseMaterial.Type == Type::Water) {
        return true;
    }
    else
    {
        // Without alpha test or blend the hit is always accepted (e.g. opaque LOD forced non-opaque for the clip volume)
        if ((props.AlphaFlags & (AlphaFlags::Test | AlphaFlags::Blend)) == 0)
            return true;

        const float3 uvw = GetBary(barycentrics);

        float alpha = props.Alpha * instance.Alpha;

        half2 texcoord0 = (half2)0, texcoord1 = (half2)0, texcoord2 = (half2)0;
        half alpha0 = (half)0, alpha1 = (half)0, alpha2 = (half)0;

        [branch]
        if (alpha > 0.0f)
        {
            // Slim fetch: only Texcoord0 (and rarely the vertex color alpha) is
            // needed here; loading full Vertex structs costs ~5x the traffic.
            const bool wantColorAlpha = UsesVertexColorAlpha(props, mesh, baseMaterial.Type);
            GetTriangleTexcoords(mesh, primitiveIndex, wantColorAlpha, texcoord0, texcoord1, texcoord2, alpha0, alpha1, alpha2);

            if (wantColorAlpha)
                alpha *= Interpolate(alpha0, alpha1, alpha2, uvw);
        }
        
        [branch]
        if (alpha > 0.0f)
        {
            const float2 texCoord = baseMaterial.TexCoord(Interpolate(texcoord0, texcoord1, texcoord2, uvw));
            
            // Only Fallout 4 has alpha blended effect support
#if defined(FALLOUT4)
            [branch]
            if (baseMaterial.Type == Type::Effect)
            {
                EffectMaterialData effectMaterial = Materials[0].Load<EffectMaterialData>(mesh.GetMaterialOffset());        
                alpha *= Textures[NonUniformResourceIndex(effectMaterial.SourceTexture)].SampleLevel(DefaultSampler, texCoord, 0).r;
            }
            else
#elif defined(SKYRIM)
            if (baseMaterial.Type == Type::DistantTree)
            {
                DistantTreeMaterialData treeMat = Materials[0].Load<DistantTreeMaterialData>(mesh.GetMaterialOffset());
                alpha *= Textures[NonUniformResourceIndex(treeMat.TreeLODAtlas)].SampleLevel(DefaultSampler, texCoord, 0).a;
            }
            else
#endif
            {
                const bool defaultSampler = UsesDefaultSampler(baseMaterial.Type);
                LightingMaterialData material = Materials[0].Load<LightingMaterialData>(mesh.GetMaterialOffset());
            
                Texture2D baseTexture = Textures[NonUniformResourceIndex(material.DiffuseTexture)];
            
                const float4 diffuse = defaultSampler ?
                baseTexture.SampleLevel(DefaultSampler, texCoord, 0) :
                baseTexture.SampleLevel(ClampSampler, texCoord, 0);
            
                alpha *= diffuse.a;

                if (IsLightingMaterial(baseMaterial.Type))
                    alpha *= material.MaterialAlpha;
            }
        }
        
        [branch]
        if (props.AlphaFlags & AlphaFlags::Test)
        {
            if (alpha < props.AlphaThreshold)
                return false;
        }

        if (props.AlphaFlags & AlphaFlags::Additive)
            alpha = 0.0f;
    
        [branch]
        if (props.AlphaFlags & AlphaFlags::Blend)
        {
            float rnd = Random(randomSeed);
            if (alpha < rnd)
                return false;
        }
    }
    
    return true;
}

// Distance-based mip selection for any-hit alpha lookups on shadow rays. Shadow
// rays regularly traverse dense alpha-tested geometry (foliage, distant trees)
// far from the shading point; sampling alpha at mip 0 there pays full texel
// density and thrashes the texture cache for a heavily denoised, stochastic
// signal. Close-range alpha (crisp silhouettes where it matters) is untouched
// because the mip only grows beyond ANYHIT_SHADOW_ALPHA_MIP_REF_DIST.
#ifndef ANYHIT_SHADOW_ALPHA_MIP
#   define ANYHIT_SHADOW_ALPHA_MIP 1
#endif
#ifndef ANYHIT_SHADOW_ALPHA_MIP_REF_DIST
#   define ANYHIT_SHADOW_ALPHA_MIP_REF_DIST 4.0
#endif
#ifndef ANYHIT_SHADOW_ALPHA_MIP_MAX
#   define ANYHIT_SHADOW_ALPHA_MIP_MAX 3.0
#endif

float ComputeShadowAlphaMip(float rayT)
{
#if ANYHIT_SHADOW_ALPHA_MIP
    return clamp(log2(max(rayT / ANYHIT_SHADOW_ALPHA_MIP_REF_DIST, 1.0)), 0.0, ANYHIT_SHADOW_ALPHA_MIP_MAX);
#else
    return 0.0;
#endif
}

float3 ComputeShadowNormal(
    Instance instance, Mesh mesh, Transform meshTransform,
    Vertex v0, Vertex v1, Vertex v2, float3 uvw,
    uint normalTextureIndex, float2 texCoord)
{
    float3x3 objectToWorld3x3 = mul((float3x3)instance.Transform, (float3x3)meshTransform.Transform);
    float3 normalWS = normalize(mul(NormalTransformMatrix(objectToWorld3x3), Interpolate(v0.Normal, v1.Normal, v2.Normal, uvw)));
    float3 tangentWS = normalize(mul(objectToWorld3x3, Interpolate(v0.Tangent, v1.Tangent, v2.Tangent, uvw)));
    float3 bitangentWS = normalize(mul(objectToWorld3x3, Interpolate(v0.Bitangent, v1.Bitangent, v2.Bitangent, uvw)));
    Texture2D normalTexture = Textures[NonUniformResourceIndex(normalTextureIndex)];
    float3 normal = normalTexture.SampleLevel(DefaultSampler, texCoord, 0).xyz;
    float3 N, T, B;
#if defined(SKYRIM)    
    NormalMap(normal, normalWS, tangentWS, bitangentWS, N, T, B);
#elif defined(FALLOUT4)
    NormalMap(normal.xy, normalWS, tangentWS, bitangentWS, N, T, B);    
#endif    
    return N;
}

float3 ComputeShadowGeometricNormal(
    Instance instance, Mesh mesh, Transform meshTransform,
    Vertex v0, Vertex v1, Vertex v2, float3 uvw)
{
    const float3x3 objectToWorld3x3 = mul((float3x3)instance.Transform, (float3x3)meshTransform.Transform);
    float3 normal = Interpolate(v0.Normal, v1.Normal, v2.Normal, uvw);

    if (!all(isfinite(normal)) || dot(normal, normal) < 1e-8f)
        normal = cross(v1.Position - v0.Position, v2.Position - v0.Position);

    if (!all(isfinite(normal)) || dot(normal, normal) < 1e-8f)
        normal = float3(0.0f, 0.0f, 1.0f);

    normal = mul(NormalTransformMatrix(objectToWorld3x3), normal);
    if (!all(isfinite(normal)) || dot(normal, normal) < 1e-8f)
        normal = float3(0.0f, 0.0f, 1.0f);

    return normalize(normal);
}

bool ApplyFresnelTransmittance(
    float3 normal, float3 F0, float3 direction,
    inout float3 transmittance, inout float3 transmitanceInOut)
{
    float3 viewDir = -normalize(direction);
    float NdotV = abs(dot(normal, viewDir));
    float3 F = BRDF::F_Schlick(F0, NdotV);
    transmittance *= (1.0f - F) / (1.0f + F);
    transmitanceInOut *= transmittance;
    if (all(transmitanceInOut < 1e-3f))
    {
        transmitanceInOut = 0.0f;
        return true;
    }
    return false;
}

bool ConsiderTransparentMaterialShadow(uint instanceIndex, uint geometryIndex, uint primitiveIndex, float2 barycentrics, float3 hitPosition, inout uint randomSeed, in float3 direction, float hitDistance, inout float3 transmitanceInOut)
{
    Instance instance;
    uint meshSlot;
    Mesh mesh = GetMesh(instanceIndex, geometryIndex, instance, meshSlot);
    if (mesh.Type == MeshType::MergedInstance)
        geometryIndex = ResolveMergedInstance(mesh, primitiveIndex);
    Properties props = GetMeshProperties(meshSlot);
    if (IsInsideLODClipVolume(props, hitPosition))
        return false;

    MaterialBaseData baseMaterial = Materials[0].Load<MaterialBaseData>(mesh.GetMaterialOffset());
    const float3 uvw = GetBary(barycentrics);
    const bool wantColorAlpha = UsesVertexColorAlpha(props, mesh, baseMaterial.Type);

    if (baseMaterial.Type == Type::Water)
    {
        const Triangle geomTriangle = GetTriangle(mesh, primitiveIndex);
        half2 texcoord0, texcoord1, texcoord2;
        half unusedAlpha0, unusedAlpha1, unusedAlpha2;
        GetTriangleTexcoords(mesh, geomTriangle, false,
            texcoord0, texcoord1, texcoord2, unusedAlpha0, unusedAlpha1, unusedAlpha2);
        const float2 texCoord = baseMaterial.TexCoord(Interpolate(texcoord0, texcoord1, texcoord2, uvw));

        Vertex v0, v1, v2;
        GetVertices(mesh, props, geomTriangle, v0, v1, v2);
        const Transform meshTransform = GetMeshTransform(mesh, geometryIndex);

        float3x3 objectToWorld3x3 = mul((float3x3)instance.Transform, (float3x3)meshTransform.Transform);
        float3 normalWS = normalize(mul(NormalTransformMatrix(objectToWorld3x3), Interpolate(v0.Normal, v1.Normal, v2.Normal, uvw)));
        float3 tangentWS = normalize(mul(objectToWorld3x3, Interpolate(v0.Tangent, v1.Tangent, v2.Tangent, uvw)));
        float3 bitangentWS = normalize(mul(objectToWorld3x3, Interpolate(v0.Bitangent, v1.Bitangent, v2.Bitangent, uvw)));

        Surface surface = (Surface)0;
        WaterMaterial(surface, texCoord, tangentWS, bitangentWS, mesh, props);

        float3 transmittance = exp(-surface.VolumeAbsorption * hitDistance);
        return ApplyFresnelTransmittance(surface.Normal, surface.F0, direction, transmittance, transmitanceInOut);
    }

    const bool isTransmissive = ((props.AlphaFlags & AlphaFlags::Transmission) != 0) || ((props.ShaderFlags & ShaderFlags::kRefraction) != 0);
    const bool isWindow = ((props.ShaderFlags & ShaderFlags::kAssumeShadowmask) != 0) &&
#if defined(SKYRIM)
        (baseMaterial.Feature == Feature::kGlowMap || baseMaterial.Type == Type::TruePBR);
#else
        (baseMaterial.Feature == Feature::kGlowMap);
#endif

    const bool needsAlphaTest = (props.AlphaFlags & AlphaFlags::Test) != 0;
    const bool needsAlphaBlend = (props.AlphaFlags & AlphaFlags::Blend) != 0;
    const bool isAdditive = (props.AlphaFlags & AlphaFlags::Additive) != 0;
    const bool needsLightingTransmissionAlpha = isTransmissive && IsLightingMaterial(baseMaterial.Type) && !isAdditive;
    const bool needsAlphaSample = needsAlphaTest || needsAlphaBlend || needsLightingTransmissionAlpha;

    // Candidates with no alpha-dependent or transmission path can be accepted
    // without loading triangle or texture data.
    if (!needsAlphaSample && !isTransmissive && !isWindow)
        return true;

    const bool needsTexcoords = needsAlphaSample || isWindow ||  (isTransmissive && baseMaterial.Type != Type::Grass);
    const bool fetchColorAlpha = needsAlphaSample && wantColorAlpha;
    const Triangle geomTriangle = GetTriangle(mesh, primitiveIndex);

    half2 texcoord0 = (half2)0, texcoord1 = (half2)0, texcoord2 = (half2)0;
    half alpha0 = (half)0, alpha1 = (half)0, alpha2 = (half)0;
    float2 texCoord = 0.0f;
    if (needsTexcoords)
    {
        GetTriangleTexcoords(mesh, geomTriangle, fetchColorAlpha, texcoord0, texcoord1, texcoord2, alpha0, alpha1, alpha2);
        texCoord = baseMaterial.TexCoord(Interpolate(texcoord0, texcoord1, texcoord2, uvw));
    }

    float alpha = 1.0f;
    if (needsAlphaSample)
    {
        const float alphaMip = ComputeShadowAlphaMip(hitDistance);
#if defined(FALLOUT4)
        [branch]
        if (baseMaterial.Type == Type::Effect)
        {
            EffectMaterialData material = Materials[0].Load<EffectMaterialData>(mesh.GetMaterialOffset());
            alpha = Textures[NonUniformResourceIndex(material.SourceTexture)].SampleLevel(DefaultSampler, texCoord, alphaMip).r;
        }
        else
#elif defined(SKYRIM)
        [branch]
        if (baseMaterial.Type == Type::DistantTree)
        {
            DistantTreeMaterialData material = Materials[0].Load<DistantTreeMaterialData>(mesh.GetMaterialOffset());
            alpha = Textures[NonUniformResourceIndex(material.TreeLODAtlas)].SampleLevel(DefaultSampler, texCoord, alphaMip).a;
        }
        else
#endif 
        {
            const bool defaultSampler = UsesDefaultSampler(baseMaterial.Type);
            LightingMaterialData material = Materials[0].Load<LightingMaterialData>(mesh.GetMaterialOffset());
            
            Texture2D baseTexture = Textures[NonUniformResourceIndex(material.DiffuseTexture)];
            
            const float4 diffuse = defaultSampler ? 
                baseTexture.SampleLevel(DefaultSampler, texCoord, alphaMip) : 
                baseTexture.SampleLevel(ClampSampler, texCoord, alphaMip);
            
            alpha = diffuse.a;

            if (IsLightingMaterial(baseMaterial.Type))
                alpha *= material.MaterialAlpha;
        }

        alpha *= props.Alpha * instance.Alpha;
        if (fetchColorAlpha)
            alpha *= Interpolate(alpha0, alpha1, alpha2, uvw);

        [branch]
        if (needsAlphaTest && alpha < props.AlphaThreshold)
            return false;

        if (isAdditive)
            alpha = 0.0f;

        [branch]
        if (needsAlphaBlend)
        {
            float rnd = Random(randomSeed);
            if (rnd > alpha)
                return false;
        }
    }
    else if (isAdditive)
    {
        alpha = 0.0f;
    }

    if (!isTransmissive && !isWindow)
        return true;

    Vertex v0, v1, v2;
    GetVertices(mesh, props, geomTriangle, v0, v1, v2);
    const Transform meshTransform = GetMeshTransform(mesh, geometryIndex);

    if (isTransmissive)
    {
        float3 transmittance = 1.0f;
        uint normalTextureIndex = 0;

        [branch]
        if (props.ShaderFlags & ShaderFlags::kRefraction)
        {
            transmittance = 1.0f; // fully transparent glass
            LightingMaterialData lightingMat = Materials[0].Load<LightingMaterialData>(mesh.GetMaterialOffset());
            normalTextureIndex = lightingMat.NormalTexture;
        }
#if defined(FALLOUT4)
        else if (baseMaterial.Type == Type::Effect)
        {
            transmittance = 1.0f; // fully transparent glass
            EffectMaterialData effectMat = Materials[0].Load<EffectMaterialData>(mesh.GetMaterialOffset());
            normalTextureIndex = effectMat.NormalTexture;
        }
#endif
        else if (IsLightingMaterial(baseMaterial.Type))
        {
            LightingMaterialData lightingMat = Materials[0].Load<LightingMaterialData>(mesh.GetMaterialOffset());
            float3 baseColor = Textures[NonUniformResourceIndex(lightingMat.DiffuseTexture)].SampleLevel(DefaultSampler, texCoord, 0).rgb;
            transmittance = lerp(float3(1.0f, 1.0f, 1.0f), baseColor, alpha);
            normalTextureIndex = lightingMat.NormalTexture;
        }

        const float3 normal = baseMaterial.Type == Type::Grass
            ? ComputeShadowGeometricNormal(instance, mesh, meshTransform, v0, v1, v2, uvw)
            : ComputeShadowNormal(instance, mesh, meshTransform, v0, v1, v2, uvw, normalTextureIndex, texCoord);
        return ApplyFresnelTransmittance(normal, 0.04f, direction, transmittance, transmitanceInOut);
    }

    if (isWindow)
    {
        float3 transmittance = 0.0f;
        float3 F0 = 0.04f;
        uint normalTextureIndex = 0;

        [branch]
        if (baseMaterial.Feature == Feature::kGlowMap)
        {
            LightingMaterialData lightingMat = Materials[0].Load<LightingMaterialData>(mesh.GetMaterialOffset());
            normalTextureIndex = lightingMat.NormalTexture;

            GlowmapMaterialDataExtra glow = Materials[0].Load<GlowmapMaterialDataExtra>(mesh.GetMaterialOffset() + kLightingSize);
            transmittance = Textures[NonUniformResourceIndex(glow.GlowTexture)].SampleLevel(DefaultSampler, texCoord, 0).rgb;

            [branch]
            if (props.ShaderFlags & ShaderFlags::kSpecular)
            {
                float3 specularColor = 0.0f;

                [branch]
                if (props.ShaderFlags & ShaderFlags::kModelSpaceNormals)
                {
                    Texture2D specularTexture = Textures[NonUniformResourceIndex(
#if defined(SKYRIM)
                        lightingMat.SpecularBackLightingTexture
#else
                        lightingMat.SmoothnessSpecMaskTexture
#endif
                    )];
                    specularColor = specularTexture.SampleLevel(DefaultSampler, texCoord, 0).r * lightingMat.SpecularColor * lightingMat.SpecularColorScale;
                }
                else
                {
                    Texture2D normalTexture = Textures[NonUniformResourceIndex(lightingMat.NormalTexture)];
                    specularColor = normalTexture.SampleLevel(DefaultSampler, texCoord, 0).a * lightingMat.SpecularColor * lightingMat.SpecularColorScale;
                }
                F0 = clamp(0.08f * specularColor, 0.02f, 0.08f);
            }
        }
#if defined(SKYRIM)
        else
        {
            PBRMaterialData pbr = Materials[0].Load<PBRMaterialData>(mesh.GetMaterialOffset());
            Texture2D rmaosTexture = Textures[NonUniformResourceIndex(pbr.RMAOSTexture)];
            Texture2D emissiveTexture = Textures[NonUniformResourceIndex(pbr.EmissiveTexture)];
            float specular = rmaosTexture.SampleLevel(DefaultSampler, texCoord, 0).a;
            float3 emissive = emissiveTexture.SampleLevel(DefaultSampler, texCoord, 0).rgb;
            transmittance = emissive;
            F0 = pbr.SpecularLevel * specular;
            normalTextureIndex = pbr.NormalTexture;
        }
#endif

        float3 normal = ComputeShadowNormal(instance, mesh, meshTransform, v0, v1, v2, uvw, normalTextureIndex, texCoord);
        return ApplyFresnelTransmittance(normal, F0, direction, transmittance, transmitanceInOut);
    }

    return true;
}
#endif // TRANSPARENCY_HLSLI

