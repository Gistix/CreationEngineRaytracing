// Adapted from SanitizeColorCS.hlsl by Kuz, Fallout 4 Community Shaders (GPL-3.0)
// https://github.com/Gistix/fallout4-community-shaders

// Replaces non-finite pixels before the game's post processing.
// A single one would reach the auto exposure, whose history never recovers from it.
#include "IsFinite.hlsli"

Texture2D<float4> Source : register(t0);
RWTexture2D<float4> Output : register(u0);

[numthreads(8, 8, 1)]
void main(uint2 id : SV_DispatchThreadID)
{
    uint width, height;
    Output.GetDimensions(width, height);
    if (id.x >= width || id.y >= height)
        return;

    const float4 color = Source[id];
    if (IsFinite(color.rgb)) {
        Output[id] = color;
        return;
    }

    // Zero would leave a black dot, use the nearest finite neighbors
    static const int2 Directions[4] = { int2(-1, 0), int2(0, -1), int2(1, 0), int2(0, 1) };
    const int2 last = int2(width, height) - 1;
    float3 sum = 0.0;
    float count = 0.0;
    [loop]
    for (int radius = 1; radius <= 16 && count == 0.0; radius *= 2) {
        [unroll]
        for (int i = 0; i < 4; i++) {
            const float3 neighbor = Source[clamp(int2(id) + Directions[i] * radius, 0, last)].rgb;
            if (IsFinite(neighbor)) {
                sum += neighbor;
                count += 1.0;
            }
        }
    }
    Output[id] = float4(count > 0.0 ? sum / count : 0.0, 1.0);
}
