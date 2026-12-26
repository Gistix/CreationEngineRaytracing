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
    float2 ClipDistance : SV_ClipDistance0;
#if defined(ALPHA_TEST)
    float2 TexCoord : TEXCOORD0;
    float VertexAlpha : TEXCOORD1;
    nointerpolation uint GeometrySlot : GEOMETRYSLOT;
    nointerpolation uint MeshSlot : MESHSLOT;
#endif
};

// The projection DFLight.hlsl (POINTOMNI) looks omni shadow maps up with. Each half covers a hemisphere of light space
// along z, depth is linear in the distance to the light. y is the signed distance to the plane between the halves.
float4 ParaboloidPosition(RasterView view, float3 relativePosition, out float hemisphere)
{
    const float4 lightSpace = mul(view.ViewProj, float4(relativePosition, 1.0f));
    const float3 position = lightSpace.xyz / lightSpace.w;
    const float distance = max(length(position), 1e-4f);
    const float3 direction = position / distance;

    const float side = (view.Flags & RasterViewFlags::ParaboloidBack) != 0 ? -1.0f : 1.0f;
    hemisphere = direction.z * side;

    // The front half's rows run along y, the back half's against it, with x mirrored
    const float2 map = direction.xy * float2(side, -1.0f) / max(1.0f + hemisphere, 1e-3f);
    return float4(map, distance / view.LightRadius, 1.0f);
}

VertexOut MainVS(in uint vertexID : SV_VertexID, in uint instanceID : SV_InstanceID)
{
    const RasterVertex rv = FetchRasterVertex(Draw.DrawIndex, vertexID, instanceID);
    const RasterView view = Views[Draw.ViewIndex];

    VertexOut o;
    float hemisphere = 1.0f;
    if ((view.Flags & RasterViewFlags::Paraboloid) != 0)
        o.Position = ParaboloidPosition(view, rv.RelativePosition, hemisphere);
    else
        o.Position = ViewClipPosition(view, rv.RelativePosition);
    o.ClipDistance = float2(LODClipDistance(rv.Props, rv.WorldPosition), hemisphere);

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
