// Depth only raster for the main camera prepass and the shadow maps.
// Opaque and two sided classes bind no pixel shader; the alpha test class binds AlphaTestPS.

#include "GPUDriven/Registers.hlsli"
#include "include/RasterGeometry.hlsli"

#include "interop/Material/MaterialBaseData.hlsli"
#if defined(FALLOUT4)
#   include "interop/Material/Fallout4/LightingMaterialData.hlsli"
#else
#   include "interop/Material/Skyrim/LightingMaterialData.hlsli"
#endif

struct VertexOut
{
    float4 Position : SV_POSITION;
    float ClipDistance : SV_ClipDistance0;
#if defined(ALPHA_TEST)
    float2 TexCoord : TEXCOORD0;
    float VertexAlpha : TEXCOORD1;
    nointerpolation uint GeometrySlot : GEOMETRYSLOT;
    nointerpolation uint MeshSlot : MESHSLOT;
#endif
};

VertexOut MainVS(in uint vertexID : SV_VertexID, in uint instanceID : SV_InstanceID)
{
    const RasterVertex rv = FetchRasterVertex(Draw.DrawIndex, vertexID, instanceID);
    const RasterView view = Views[Draw.ViewIndex];

    VertexOut o;
    o.Position = ViewClipPosition(view, rv.RelativePosition);
    o.ClipDistance = LODClipDistance(rv.Props, rv.WorldPosition);

#if defined(ALPHA_TEST)
    o.TexCoord = rv.Vertex.Texcoord0;
    o.VertexAlpha = rv.Mesh.VertexDesc.HasFlag(VertexFlags::Colors) ? rv.Vertex.Color.unpack().w : 1.0f;
    o.GeometrySlot = rv.GeometrySlot;
    o.MeshSlot = rv.MeshSlot;
#endif

    return o;
}

#if defined(ALPHA_TEST)
// Mirrors ZPrePass.hlsl's ALPHA_TEST pixel shader: base texture alpha times vertex alpha against the threshold.
void AlphaTestPS(in VertexOut i)
{
    const Mesh mesh = Meshes[NonUniformResourceIndex(i.GeometrySlot)];
    const Properties props = PropertiesBuffer.Load<Properties>(i.MeshSlot * sizeof(Properties));

    const MaterialBaseData base = Materials[0].Load<MaterialBaseData>(mesh.GetMaterialOffset());

    // The cull pass only classifies Lighting materials as alpha tested
    const LightingMaterialData material = Materials[0].Load<LightingMaterialData>(mesh.GetMaterialOffset());
    const float2 texCoord = base.TexCoord(i.TexCoord);

    const float alpha = Textures[NonUniformResourceIndex(material.DiffuseTexture)].Sample(DefaultSampler, texCoord).a;

    clip(alpha * saturate(i.VertexAlpha) - (float)props.AlphaThreshold);
}
#endif
