// Adapted from FullscreenVS.hlsl by Kuz, Fallout 4 Community Shaders (GPL-3.0)
// https://github.com/Gistix/fallout4-community-shaders
float4 main(uint vertex : SV_VertexID) : SV_Position
{
    const float2 uv = float2((vertex << 1) & 2, vertex & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
