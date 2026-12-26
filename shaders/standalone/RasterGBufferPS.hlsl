// Writes the GPU driven raster's G-buffer and depth into the game's prepass targets, before the game draws the rest.
// Depth tested against the game's Z prepass, so either side wins per pixel.
Texture2D<float4> Albedo : register(t0);
Texture2D<float4> Normal : register(t1);
Texture2D<float4> Material : register(t2);
Texture2D<float4> AuxA : register(t3);
Texture2D<float4> SpecTint : register(t4);
Texture2D<float4> MotionVectors : register(t5);
Texture2D<float> Depth : register(t6);

struct PSOutput
{
    float4 Albedo : SV_Target0;
    float4 Normal : SV_Target1;
    float4 Material : SV_Target2;
    float4 AuxA : SV_Target3;
    float4 SpecTint : SV_Target4;
    float4 MotionVectors : SV_Target5;
    float Depth : SV_Depth;
};

// kShadingClassHair in DeferredGBuffer.hlsl
static const float HairClass = 1.0 / 255.0;

PSOutput main(float4 position : SV_Position)
{
    const int3 pixel = int3(position.xy, 0);

    // The far plane where the raster drew nothing
    const float depth = Depth.Load(pixel);
    if (depth >= 1.0)
        discard;

    PSOutput output;
    output.Albedo = Albedo.Load(pixel);
    output.Normal = Normal.Load(pixel);
    output.Material = Material.Load(pixel);
    output.AuxA = AuxA.Load(pixel);
    output.SpecTint = SpecTint.Load(pixel);
    output.MotionVectors = MotionVectors.Load(pixel);
    output.Depth = depth;

    // The raster encodes strand directions to [0, 1], the game's shaders store and read them unencoded
    if (abs(output.AuxA.w - HairClass) < 0.25 / 255.0)
        output.AuxA.xyz = saturate(output.AuxA.xyz * 2.0 - 1.0);

    return output;
}
