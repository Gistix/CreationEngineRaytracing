// Writes one shadow view of the GPU driven raster into the game's shadow map.
Texture2DArray<float> ShadowDepth : register(t0);

cbuffer Constants : register(b0)
{
    // Pixel of the game's map to texel of the raster's
    float2 Offset;
    float Scale;
    uint Slice;
};

float main(float4 position : SV_Position) : SV_Depth
{
    // The far plane where the raster drew nothing
    const float depth = ShadowDepth.Load(int4(position.xy * Scale + Offset, Slice, 0));
    if (depth >= 1.0)
        discard;
    return depth;
}
