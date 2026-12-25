#ifndef STANDALONE_GAME_COLOR_HLSLI
#define STANDALONE_GAME_COLOR_HLSLI

// The path tracer works in linear light. Skyrim lights, blends and tonemaps its scene in gamma space,
// Fallout 4 does it in linear.
#if defined(SKYRIM)
static const float GameGamma = 2.2;

float3 GameToLinear(float3 color) { return pow(max(color, 0.0), GameGamma); }
float3 LinearToGame(float3 color) { return pow(max(color, 0.0), 1.0 / GameGamma); }
#else
float3 GameToLinear(float3 color) { return color; }
float3 LinearToGame(float3 color) { return color; }
#endif

#endif
