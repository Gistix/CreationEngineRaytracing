// Fallout 4 deferred G-buffer from the raster, in the engine's own prepass layout
// (Community Shaders package/Shaders/DFPrepass.hlsl, opaque permutations: !BLEND):
//   SV_Target0 albedo    rgb albedo, a SpecularParam.z
//   SV_Target1 normal    view space sphere map XY
//   SV_Target2 material  x wetness specular, y material id / 255, z sqrt(wet smoothness * 0.02), w saturate(material id)
//   SV_Target3 auxA      x smoothness, y specular, z SpecularParam.w * 0.01, w 1
//   SV_Target4 specTint  rgb emissive color (glow mapped), a 1 - vertex AO (Community Shaders' FO4_PREPASS_VERTEX_AO)
//   SV_Target5 motion    (currNDC - prevNDC) * (-0.5, 0.5), unjittered
// Drawn with depth EQUAL against the main view's prepass depth, so every pixel shades once.

#ifndef RASTER
#	define RASTER
#endif

#include "GPUDriven/Registers.hlsli"

#include "include/Surface.hlsli"
#include "include/SurfaceMaker.hlsli"

#include "include/RasterGeometry.hlsli"

struct VertexOut
{
    float4 Position      : SV_POSITION;
    float  ClipDistance  : SV_ClipDistance0;
    float3 WorldPosition : POSITION;
    float2 TexCoord      : TEXCOORD;
    float3 Normal        : NORMAL;
    float3 Tangent       : TANGENT;
    float3 Bitangent     : BITANGENT;
    float4 Color         : COLOR0;
    float4 LandBlend0    : COLOR1;
    float4 LandBlend1    : COLOR2;
    nointerpolation uint GeometrySlot : GEOMETRYSLOT;
    nointerpolation uint MeshIndex : MESHINDEX;
    float4 CurrentClip  : CURRCLIP;
    float4 PreviousClip : PREVCLIP;
};

VertexOut MainVS(in uint vertexID : SV_VertexID, in uint instanceID : SV_InstanceID)
{
    VertexOut o;

    const RasterVertex rv = FetchRasterVertex(Draw.DrawIndex, vertexID, instanceID);
    const RasterAttributes attributes = GetRasterAttributes(rv);

    // Same position math as Depth.hlsl's MainVS: the EQUAL depth test relies on it (ViewClipPosition is precise)
    o.Position = ViewClipPosition(Views[Draw.ViewIndex], rv.RelativePosition);
    o.ClipDistance = LODClipDistance(rv.Props, rv.WorldPosition);
    o.WorldPosition = rv.WorldPosition;
    o.TexCoord = rv.Vertex.Texcoord0;
    o.Normal = attributes.Normal;
    o.Tangent = attributes.Tangent;
    o.Bitangent = attributes.Bitangent;
    o.Color = attributes.Color;
    o.LandBlend0 = attributes.LandBlend0;
    o.LandBlend1 = attributes.LandBlend1;
    o.GeometrySlot = rv.GeometrySlot;
    o.MeshIndex = rv.MeshSlot;

    o.CurrentClip = mul(Camera.ViewProj, float4(rv.RelativePosition, 1.0f));
    o.PreviousClip = mul(Camera.PrevViewProj, float4(rv.PrevRelativePosition, 1.0f));

    return o;
}

struct PixelOut
{
    float4 Albedo        : SV_TARGET0;
    float2 Normal        : SV_TARGET1;
    float4 Material      : SV_TARGET2;
    float4 AuxA          : SV_TARGET3;
    float4 SpecTint      : SV_TARGET4;
    float2 MotionVectors : SV_TARGET5;
};

// DFPrepass.hlsl: view space normal facing the camera (z <= 0), sphere map encoded
float2 EncodeVanillaNormal(float3 normalWS)
{
    const float3 normalVS = mul(normalWS, (float3x3)Camera.ViewInverse);
    const float3 n = normalize(float3(normalVS.xy, min(normalVS.z, 0.0f)));
    const float octZ = sqrt(n.z * -8.0f + 8.0f);
    return n.xy / octZ + 0.5f;
}

// The engine's per draw prepass constants (BSLightingShader cb2) rebuilt from CERT's material data, dry weather.
// TODO: confirm each field against a RenderDoc capture of the stock prepass cb2:
//   - SpecularParam.xy is assumed to be (smoothness, specular scale), the dry scroll anchor;
//   - SpecularParam.zw (albedo.w and auxA.z) and the material id have no CERT source yet (written as 0);
//   - wetness (WetnessControl_*, WorldWetnessAndRainTransition) is not applied.
struct VanillaPrepassParams
{
    float2 SpecularAnchor;
    float SpecularParamZ;
    float SpecularParamW;
    float MaterialID;
    float3 Emissive;
};

VanillaPrepassParams GetVanillaPrepassParams(Mesh mesh, Properties props, float2 texCoord)
{
    VanillaPrepassParams p = (VanillaPrepassParams)0;

#if defined(FALLOUT4)
    const LightingMaterialData material = Materials[0].Load<LightingMaterialData>(mesh.GetMaterialOffset());

    p.SpecularAnchor = float2(material.Smoothness, material.SpecularColorScale);

    // BSLightingShader::SetupGeometry linearizes the scaled emit color, the glow map tints it
    if (props.ShaderFlags & ShaderFlags::kOwnEmit)
    {
        p.Emissive = pow(max(props.EmissiveColor.rgb * props.EmissiveColor.a, 0.0f), 2.2f);

        if (material.Feature == Feature::kGlowMap)
        {
            const GlowmapMaterialDataExtra glow = Materials[0].Load<GlowmapMaterialDataExtra>(mesh.GetMaterialOffset() + kLightingSize);
            p.Emissive *= Textures[NonUniformResourceIndex(glow.GlowTexture)].Sample(DefaultSampler, texCoord).rgb;
        }
    }
#endif

    return p;
}

PixelOut MainPS(in VertexOut i, in bool isFrontFace : SV_IsFrontFace)
{
    PixelOut o;

    const Mesh mesh = Meshes[NonUniformResourceIndex(i.GeometrySlot)];
    const Properties props = PropertiesBuffer.Load<Properties>(i.MeshIndex * sizeof(Properties));

    // Back faces (two sided geometry) negate the tangent space normal's z like the stock prepass (isFrontFace), the
    // same as flipping the vertex normal. Two sided meshes often carry flipped copies of their faces, and either copy
    // may win the depth EQUAL test per pixel: both must write the same normal.
    const float3 vertexNormal = isFrontFace ? i.Normal : -i.Normal;

    // Albedo and the shading normal come from the shared material code (palette, skin tint, landscape blending, MSN)
    const Surface surface = SurfaceMaker::make(i.WorldPosition, i.TexCoord, vertexNormal, i.Tangent, i.Bitangent, i.Color, i.LandBlend0, i.LandBlend1, mesh, props);

    if (props.AlphaFlags & AlphaFlags::Test && surface.Alpha < props.AlphaThreshold)
        discard;

    const MaterialBaseData base = Materials[0].Load<MaterialBaseData>(mesh.GetMaterialOffset());
    const float2 texCoord = base.TexCoord(i.TexCoord);

    const VanillaPrepassParams params = GetVanillaPrepassParams(mesh, props, texCoord);

    // Smoothness (y) and specular (x) mask, the stock prepass' g_tMaterial sample
    // TODO: landscape (LandMaterial) blends six of these; it gets the default mask until the blend is shared
    float2 specMask = float2(1.0f, 1.0f);
#if defined(FALLOUT4)
    if (base.Type == Type::Lighting && base.Feature != Feature::kMultiTexLand && base.Feature != Feature::kLODLand)
    {
        const LightingMaterialData material = Materials[0].Load<LightingMaterialData>(mesh.GetMaterialOffset());
        specMask = Textures[NonUniformResourceIndex(material.SmoothnessSpecMaskTexture)].Sample(DefaultSampler, texCoord).xy;
    }
#endif

    o.Albedo = float4(surface.Albedo, params.SpecularParamZ);
    o.Normal = EncodeVanillaNormal(surface.Normal);

    o.Material = float4(0.0f, params.MaterialID * (1.0f / 255.0f), 0.0f, saturate(params.MaterialID));

    o.AuxA.x = specMask.y * params.SpecularAnchor.x;
    o.AuxA.y = specMask.x * params.SpecularAnchor.y;
    o.AuxA.z = params.SpecularParamW * 0.01f;
    o.AuxA.w = 1.0f;

    // Vertex AO as Community Shaders' FO4_PREPASS_VERTEX_AO writes it, landscape colors aren't AO
    const bool vertexAO = mesh.VertexDesc.HasFlag(VertexFlags::Colors) && !mesh.VertexDesc.HasFlag(VertexFlags::LandData);
    o.SpecTint = float4(params.Emissive, vertexAO ? 1.0f - max(max(i.Color.x, i.Color.y), i.Color.z) : 0.0f);

    const float2 currNDC = i.CurrentClip.xy / i.CurrentClip.w;
    const float2 prevNDC = i.PreviousClip.xy / i.PreviousClip.w;
    o.MotionVectors = (currNDC - prevNDC) * float2(-0.5f, 0.5f);

    return o;
}
