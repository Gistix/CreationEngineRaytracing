#ifndef STANDALONE_GAME_COLOR_HLSLI
#define STANDALONE_GAME_COLOR_HLSLI

// The path tracer works in linear light. Skyrim lights, blends and tonemaps its scene in gamma space,
// Fallout 4 does it in linear. So does Skyrim with Community Shaders' linear lighting.
#if defined(SKYRIM)
cbuffer GameColorConstants : register(b1)
{
    uint GameIsLinear;
};

static const float GameGamma = 2.2;

float3 GameToLinear(float3 color) { return GameIsLinear ? max(color, 0.0) : pow(max(color, 0.0), GameGamma); }
float3 LinearToGame(float3 color) { return GameIsLinear ? max(color, 0.0) : pow(max(color, 0.0), 1.0 / GameGamma); }
#else
float3 GameToLinear(float3 color) { return color; }
float3 LinearToGame(float3 color) { return color; }
#endif

#endif
