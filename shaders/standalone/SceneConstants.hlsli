#ifndef STANDALONE_SCENE_CONSTANTS_HLSLI
#define STANDALONE_SCENE_CONSTANTS_HLSLI

// Matches Constants in src/Standalone/Composite.cpp
cbuffer SceneConstants : register(b0)
{
    uint2 TraceExtent;
    uint FogEnabled;
    uint Pad;
    row_major float4x4 ClipToCameraRelative; // Inverse unjittered view-projection
    float4 CameraRelative;                   // xyz: camera origin minus PosAdjust, w: PosAdjust.z
    float4 FogDistanceAndLowHeightRamps;
    float4 FogColor0;                        // Near low color, w: power
    float4 FogColor1;                        // Near high color, w: clamp
    float4 FogColor2;                        // Far low color, w: high density scale
    float4 FogColor3;                        // Far high color
    float4 FogHeightRamps;
    float4 SunDirection;                     // Towards the sun, w: glare intensity
    float4 SunColor;                         // w: glare power
};

#endif
