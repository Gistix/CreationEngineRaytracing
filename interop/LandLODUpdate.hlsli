#ifndef LANDLOD_UPDATE_HLSL
#define LANDLOD_UPDATE_HLSL

#include "Interop.h"

INTEROP_STRUCT(LandLODUpdate, 4)
{
	uint Index;
    uint VertexCount;
    uint VertexStride;
    INTEROP_ROW_MAJOR(float3x4) Transform;
    uint Flags;  // LandLODUpdateFlags
};
VALIDATE_ALIGNMENT(LandLODUpdate, 4);
VALIDATE_SIZE(LandLODUpdate, 64);

namespace LandLODUpdateFlags
{
    // Positions are float3. Otherwise they are half4 (Fallout 4 shapes without VF_FULLPREC).
    static const uint FullPrecision = 1u << 0;
}

#endif